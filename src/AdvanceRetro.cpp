// SPDX-FileCopyrightText: 2026 AdvanceRetro
// SPDX-License-Identifier: GPL-2.0-or-later

// AdvanceRetro: modo integrado do PS3 (veja AdvanceRetro.h). Escrito com ajuda de IA (AI-assisted).

#include "stdafx.h"
#include "AdvanceRetro.h"
#include "rpcs3_version.h"
#include "rpcs3qt/gui_application.h"

#include "Emu/System.h"
#include "Emu/system_config.h"
#include "Emu/system_progress.hpp"
#include "Emu/system_utils.hpp"
#include "Emu/Io/PadHandler.h"
#include "Emu/Io/pad_types.h"
#include "Emu/Io/pad_config.h"
#include "Input/pad_thread.h"
#include "util/logs.hpp"

#include <QCloseEvent>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QObject>
#include <QRegularExpression>
#include <QString>
#include <QTimer>
#include <QTranslator>
#include <QWindow>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

LOG_CHANNEL(ar_log, "AdvanceRetro");

extern atomic_t<bool> g_user_asked_for_screenshot;
extern atomic_t<bool> g_disable_frame_limit;
extern std::string g_input_config_override;

namespace
{
	constexpr size_t MAX_LINE = 4096;
	// do canal do PS3 (o "emu" do hello diz de quem é). 2: botões escolhidos no app (AdvanceRetro-botoes.txt) e botão PS
	constexpr int PROTOCOL_VERSION = 3;

	// ---------------------------------------------------------------------------------------------------------------
	// Canal local: o app é o servidor, nós somos o cliente. Leitura numa thread própria, escrita de qualquer thread.
	// ---------------------------------------------------------------------------------------------------------------
	class Transport
	{
	public:
		~Transport() { Close(); }

		bool Open(const std::string& address)
		{
#ifdef _WIN32
			static constexpr std::string_view prefix = "\\\\.\\pipe\\advanceretro-";
			if (address.size() <= prefix.size() || address.compare(0, prefix.size(), prefix) != 0 || address.size() > 200)
				return false;
			const std::wstring wide = QString::fromStdString(address).toStdWString();
			for (int attempt = 0; attempt < 2; attempt++)
			{
				m_pipe = CreateFileW(wide.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
				if (m_pipe != INVALID_HANDLE_VALUE)
					break;
				if (GetLastError() != ERROR_PIPE_BUSY || !WaitNamedPipeW(wide.c_str(), 2000))
					return false;
			}
			if (m_pipe == INVALID_HANDLE_VALUE)
				return false;
			m_read_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
			m_write_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
			m_cancel_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
			if (!m_read_event || !m_write_event || !m_cancel_event)
			{
				Close();
				return false;
			}
			return true;
#else
			static constexpr std::string_view marker = "advanceretro-";
			if (address.empty() || address.front() != '/' || address.find(marker) == std::string::npos)
				return false;
			sockaddr_un sa = {};
			if (address.size() >= sizeof(sa.sun_path))
				return false;
			sa.sun_family = AF_UNIX;
			std::memcpy(sa.sun_path, address.c_str(), address.size());
			m_fd = socket(AF_UNIX, SOCK_STREAM, 0);
			if (m_fd < 0)
				return false;
			fcntl(m_fd, F_SETFD, FD_CLOEXEC);
			if (connect(m_fd, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) != 0 || pipe(m_cancel_pipe) != 0)
			{
				Close();
				return false;
			}
			return true;
#endif
		}

		void Close()
		{
#ifdef _WIN32
			if (m_pipe != INVALID_HANDLE_VALUE)
				CloseHandle(m_pipe);
			m_pipe = INVALID_HANDLE_VALUE;
			for (HANDLE* h : {&m_read_event, &m_write_event, &m_cancel_event})
			{
				if (*h)
					CloseHandle(*h);
				*h = nullptr;
			}
#else
			if (m_fd >= 0)
				close(m_fd);
			m_fd = -1;
			for (int& fd : m_cancel_pipe)
			{
				if (fd >= 0)
					close(fd);
				fd = -1;
			}
#endif
		}

		// >0: bytes lidos; 0: o app fechou o canal; -1: erro ou leitura cancelada
		int Read(char* buf, int size)
		{
#ifdef _WIN32
			for (;;)
			{
				OVERLAPPED ov = {};
				ov.hEvent = m_read_event;
				ResetEvent(m_read_event);
				DWORD got = 0;
				if (!ReadFile(m_pipe, buf, static_cast<DWORD>(size), nullptr, &ov))
				{
					const DWORD err = GetLastError();
					if (err == ERROR_BROKEN_PIPE)
						return 0;
					if (err != ERROR_IO_PENDING)
						return -1;
					const HANDLE waits[2] = {m_read_event, m_cancel_event};
					if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0)
					{
						CancelIoEx(m_pipe, &ov);
						GetOverlappedResult(m_pipe, &ov, &got, TRUE);
						return -1;
					}
				}
				if (!GetOverlappedResult(m_pipe, &ov, &got, FALSE))
					return (GetLastError() == ERROR_BROKEN_PIPE) ? 0 : -1;
				if (got > 0)
					return static_cast<int>(got);
			}
#else
			for (;;)
			{
				pollfd fds[2] = {{m_fd, POLLIN, 0}, {m_cancel_pipe[0], POLLIN, 0}};
				if (poll(fds, 2, -1) < 0)
				{
					if (errno == EINTR)
						continue;
					return -1;
				}
				if (fds[1].revents)
					return -1;
				const ssize_t got = recv(m_fd, buf, static_cast<size_t>(size), 0);
				if (got < 0 && errno == EINTR)
					continue;
				return (got < 0) ? -1 : static_cast<int>(got);
			}
#endif
		}

		void CancelRead()
		{
#ifdef _WIN32
			if (m_cancel_event)
				SetEvent(m_cancel_event);
#else
			if (m_cancel_pipe[1] >= 0)
			{
				const char b = 1;
				[[maybe_unused]] const ssize_t ignored = write(m_cancel_pipe[1], &b, 1);
			}
#endif
		}

		bool Write(std::string_view data)
		{
			std::unique_lock lock(m_write_mutex);
			size_t off = 0;
			while (off < data.size())
			{
#ifdef _WIN32
				if (m_pipe == INVALID_HANDLE_VALUE)
					return false;
				OVERLAPPED ov = {};
				ov.hEvent = m_write_event;
				ResetEvent(m_write_event);
				DWORD written = 0;
				if (!WriteFile(m_pipe, data.data() + off, static_cast<DWORD>(data.size() - off), nullptr, &ov) &&
					GetLastError() != ERROR_IO_PENDING)
					return false;
				if (!GetOverlappedResult(m_pipe, &ov, &written, TRUE))
					return false;
				off += written;
#else
				if (m_fd < 0)
					return false;
#ifdef MSG_NOSIGNAL
				const ssize_t written = send(m_fd, data.data() + off, data.size() - off, MSG_NOSIGNAL);
#else
				const ssize_t written = send(m_fd, data.data() + off, data.size() - off, 0);
#endif
				if (written < 0)
				{
					if (errno == EINTR)
						continue;
					return false;
				}
				off += static_cast<size_t>(written);
#endif
			}
			return true;
		}

	private:
#ifdef _WIN32
		HANDLE m_pipe = INVALID_HANDLE_VALUE;
		HANDLE m_read_event = nullptr;
		HANDLE m_write_event = nullptr;
		HANDLE m_cancel_event = nullptr;
#else
		int m_fd = -1;
		int m_cancel_pipe[2] = {-1, -1};
#endif
		std::mutex m_write_mutex;
	};

	struct State
	{
		std::string address;
		quintptr parent = 0;
		bool requested = false;

		Transport transport;
		std::thread reader;
		std::atomic_bool connected{false};
		std::atomic_bool shutting_down{false};
		std::atomic<u32> frames{0};

		QObject* context = nullptr; // vive na thread da interface: os comandos rodam nela
		QTimer* perf_timer = nullptr;
		QWindow* window = nullptr;
		QWindow* foreign_parent = nullptr;

		std::chrono::steady_clock::time_point last_perf;
		std::string last_progress;
		bool stopping = false; // o app pediu para sair
		bool restarting = false; // o app pediu para reiniciar
		bool drawn = false; // o jogo já mostrou o primeiro quadro
		bool have_bounds = false;
		bool hidden = false;
		bool hide_cursor = false;
		int bx = 0, by = 0, bw = 1, bh = 1; // pixels físicos, relativos à área do app
	};

	State s_state;

	// ---------------------------------------------------------------------------------------------------------------
	// JSON (só o que mandamos: textos curtos, números e booleanos)
	// ---------------------------------------------------------------------------------------------------------------
	std::string JsonString(std::string_view v)
	{
		std::string out;
		out.reserve(v.size() + 2);
		out.push_back('"');
		for (const char ch : v)
		{
			const unsigned char c = static_cast<unsigned char>(ch);
			switch (c)
			{
				case '"': out += "\\\""; break;
				case '\\': out += "\\\\"; break;
				case '\n': out += "\\n"; break;
				case '\r': out += "\\r"; break;
				case '\t': out += "\\t"; break;
				default:
					if (c < 0x20)
					{
						char esc[8];
						std::snprintf(esc, sizeof(esc), "\\u%04x", c);
						out += esc;
					}
					else
					{
						out.push_back(ch);
					}
					break;
			}
		}
		out.push_back('"');
		return out;
	}

	// sem printf: no Windows em português ele escreveria a vírgula no lugar do ponto, e o app recusaria a linha
	std::string JsonNumber(double v)
	{
		if (!std::isfinite(v) || v < 0.0 || v > 1e9)
			v = 0.0;
		const u64 cents = static_cast<u64>(std::llround(v * 100.0));
		const std::string frac = std::to_string(cents % 100);
		return std::to_string(cents / 100) + (frac.size() < 2 ? ".0" : ".") + frac;
	}

	void Send(const std::string& json)
	{
		if (!s_state.connected.load(std::memory_order_acquire))
			return;
		if (json.size() + 1 > MAX_LINE)
			return;
		std::string line = json;
		line.push_back('\n');
		if (!s_state.transport.Write(line))
			s_state.connected.store(false, std::memory_order_release);
	}

	void SendAck(std::string_view cmd) { Send("{\"ev\":\"ack\",\"cmd\":" + JsonString(cmd) + "}"); }

	void SendError(std::string_view cmd, std::string_view message)
	{
		// o comando volta sem caracteres estranhos e curto (o app mostra só um resumo)
		std::string safe;
		for (const char c : cmd.substr(0, 32))
			safe.push_back((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ? c : '?');
		Send("{\"ev\":\"error\",\"cmd\":" + JsonString(safe) + ",\"message\":" + JsonString(message.substr(0, 200)) + "}");
	}

	void SendState(const char* state)
	{
		std::string id = Emu.GetTitleID();
		// só o código do jogo (ex.: BLUS30443); qualquer outra coisa vai vazia
		if (id.size() > 16 || !std::all_of(id.begin(), id.end(), [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-'; }))
			id.clear();
		Send(std::string("{\"ev\":\"state\",\"state\":\"") + state + "\",\"game\":" + JsonString(id) + "}");
	}

	// corta em no máximo `max` bytes sem partir uma letra acentuada no meio
	std::string Shorten(std::string text, size_t max)
	{
		if (text.size() <= max)
			return text;
		while (max > 0 && (static_cast<unsigned char>(text[max]) & 0xC0) == 0x80)
			max--;
		text.resize(max);
		return text;
	}

	// a cada segundo: quadros por segundo e, enquanto o RPCS3 prepara o jogo (na primeira vez leva minutos), o andamento
	void Tick()
	{
		const auto now = std::chrono::steady_clock::now();
		const double seconds = std::chrono::duration<double>(now - s_state.last_perf).count();
		s_state.last_perf = now;
		const u32 frames = s_state.frames.exchange(0);

		const std::string text = Shorten(g_progr_text, 200);
		const u32 total = g_progr_ptotal, done = g_progr_pdone;
		const std::string progress = text.empty() ? std::string() : "{\"ev\":\"progress\",\"text\":" + JsonString(text) +
			",\"done\":" + std::to_string(std::min(done, total)) + ",\"total\":" + std::to_string(total) + "}";
		if (progress != s_state.last_progress)
		{
			s_state.last_progress = progress;
			Send(progress.empty() ? "{\"ev\":\"progress\",\"text\":\"\",\"done\":0,\"total\":0}" : progress);
		}

		if (Emu.IsRunning() && s_state.drawn && seconds > 0.2)
			Send("{\"ev\":\"perf\",\"fps\":" + JsonNumber(frames / seconds) + ",\"vps\":" + std::to_string(g_cfg.video.vblank_rate.get()) + "}");
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Comandos do app (validados aqui de novo, mesmo que o app já valide)
	// ---------------------------------------------------------------------------------------------------------------
	std::optional<int> ParseInt(std::string_view s, int min, int max)
	{
		if (s.empty() || s.size() > 6)
			return std::nullopt;
		bool neg = false;
		size_t i = 0;
		if (s[0] == '-')
		{
			neg = true;
			i = 1;
			if (s.size() == 1)
				return std::nullopt;
		}
		int v = 0;
		for (; i < s.size(); i++)
		{
			if (s[i] < '0' || s[i] > '9')
				return std::nullopt;
			v = v * 10 + (s[i] - '0');
		}
		if (neg)
			v = -v;
		if (v < min || v > max)
			return std::nullopt;
		return v;
	}

	std::vector<std::string_view> SplitWords(std::string_view line)
	{
		std::vector<std::string_view> words;
		size_t i = 0;
		while (i < line.size() && words.size() < 8)
		{
			while (i < line.size() && line[i] == ' ')
				i++;
			const size_t start = i;
			while (i < line.size() && line[i] != ' ')
				i++;
			if (i > start)
				words.push_back(line.substr(start, i - start));
		}
		return words;
	}

#ifdef _WIN32
	// a janela do app (Chromium) não guarda uma imagem própria no Windows, e o que o Vulkan desenha do jeito comum numa janela
	// dentro dela não aparece. "Em camadas", a do jogo passa a ter a imagem dela (pede o Windows 8 no manifesto do programa)
	void OwnSurface(HWND hwnd)
	{
		const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
		if (style & WS_EX_LAYERED)
			return;
		SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | WS_EX_LAYERED);
		if (!SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA))
			ar_log.error("A janela do jogo ficou sem imagem própria (erro %d).", static_cast<u32>(GetLastError()));
	}
#endif

	void ApplyBounds()
	{
		QWindow* window = s_state.window;
		if (!window || !s_state.have_bounds || !AdvanceRetro::IsEmbedded())
			return;
#ifdef _WIN32
		OwnSurface(reinterpret_cast<HWND>(window->winId())); // o Qt refaz o estilo da janela ao mudar os "flags"
		// o app manda pixels físicos: vão direto para o Windows, sem arredondar pela escala da tela. HWND_TOP: ao mudar de
		// tamanho, o Chromium do app põe a janela invisível dele por cima da nossa, e os cliques no jogo iriam para o app
		if (SetWindowPos(reinterpret_cast<HWND>(window->winId()), HWND_TOP, s_state.bx, s_state.by, s_state.bw, s_state.bh,
				SWP_NOOWNERZORDER | SWP_NOACTIVATE))
			return;
#endif
		// fora do Windows a janela filha usa pixels lógicos do Qt
		const qreal dpr = std::max<qreal>(window->devicePixelRatio(), 0.25);
		const auto logical = [dpr](int v) { return static_cast<int>(std::lround(v / dpr)); };
		window->setGeometry(logical(s_state.bx), logical(s_state.by), std::max(1, logical(s_state.bw)), std::max(1, logical(s_state.bh)));
	}

	void ApplyCursor()
	{
		if (s_state.window && AdvanceRetro::IsEmbedded())
			s_state.window->setCursor(s_state.hide_cursor ? Qt::BlankCursor : Qt::ArrowCursor);
	}

	// a janela aparece quando o jogo já tem imagem, o app já disse o lugar dela e o menu do app não está aberto
	void ShowIfReady()
	{
		if (!s_state.window || !s_state.drawn || !s_state.have_bounds || s_state.hidden)
			return;
		ApplyBounds();
		s_state.window->show();
		ApplyBounds(); // o Qt recoloca a janela ao mostrar
		s_state.window->requestActivate();
	}

	void QuitApp()
	{
		// quit() pede às janelas; se alguma segurar, exit() sai de vez
		QTimer::singleShot(1500, qApp, []() { QCoreApplication::exit(0); });
		QCoreApplication::quit();
	}

	void StopGame()
	{
		if (s_state.stopping)
			return;
		s_state.stopping = true;
		s_state.restarting = false;
		if (Emu.IsStopped())
		{
			QuitApp();
			return;
		}
		// parado no menu de pausa, o jogo não responde ao pedido de sair: volta a rodar para poder fechar os arquivos dele
		if (Emu.IsPaused())
			Emu.Resume();
		Emu.GracefulShutdown(true, true); // sem interface, o RPCS3 fecha o programa quando o jogo termina
	}

	struct Setting
	{
		std::string_view key;
		int min, max;
		void (*apply)(int);
	};

	// todas podem mudar com o jogo aberto (são "dynamic" na configuração do RPCS3)
	const Setting SETTINGS[] = {
		{"scale", 25, 800, [](int v) { g_cfg.video.resolution_scale_percent.set(v); }},
		{"volume", 0, 100, [](int v) { g_cfg.audio.volume.set(v); }},
		{"vsync", 0, 1, [](int v) { g_cfg.video.vsync.set(v ? vsync_mode::full : vsync_mode::off); }},
		{"stretch", 0, 1, [](int v) { g_cfg.video.stretch_to_display_area.set(v != 0); }},
		{"upscaler", 0, 2, [](int v) { g_cfg.video.output_scaling.set(v == 0 ? output_scaling_mode::nearest : v == 1 ? output_scaling_mode::bilinear : output_scaling_mode::fsr); }},
		{"sharpen", 0, 100, [](int v) { g_cfg.video.rcas_sharpening_intensity.set(v); }},
		{"show_fps", 0, 1, [](int v) { g_cfg.video.perf_overlay.enabled.set(v != 0); }},
		{"cursor", 0, 1, [](int v) { s_state.hide_cursor = (v == 0); ApplyCursor(); }},
	};

	// o que o app já mudou neste jogo (-1: nada). Ao reiniciar, o RPCS3 lê a configuração do disco de novo e isso se perderia
	int s_chosen[std::size(SETTINGS)];
	const bool s_chosen_ready = (std::fill(std::begin(s_chosen), std::end(s_chosen), -1), true);

	void ReapplySettings()
	{
		for (size_t i = 0; i < std::size(SETTINGS); i++)
			if (s_chosen_ready && s_chosen[i] >= 0)
				SETTINGS[i].apply(s_chosen[i]);
	}

	// "input": botões de quem está jogando de longe (o amigo ou o celular), um número por jogador: os 16 botões, as quatro
	// alavancas (8 bits cada) e, no bit 63, se ele está jogando. Quem lê é a thread dos controles
	constexpr u64 REMOTE_ON = 1ull << 63;
	std::array<std::atomic<u64>, 4> s_remote{};

	void HandleCommand(const std::string& line)
	{
		const std::vector<std::string_view> w = SplitWords(line);
		if (w.empty())
			return;
		const std::string_view cmd = w[0];
		const size_t n = w.size();

		if (n == 1 && cmd == "pause")
		{
			// "false": sem o aviso de "aperte para continuar" do RPCS3, porque o menu é o do app
			if (Emu.IsPaused() || Emu.Pause(false, false))
				SendAck(cmd);
			else
				SendError(cmd, "o jogo ainda não começou");
		}
		else if (n == 1 && cmd == "resume")
		{
			Emu.Resume();
			SendAck(cmd);
		}
		else if (n == 1 && cmd == "stop")
		{
			SendAck(cmd);
			StopGame();
		}
		else if (n == 1 && cmd == "reset")
		{
			if (Emu.IsStopped())
			{
				SendError(cmd, "nenhum jogo aberto");
				return;
			}
			SendAck(cmd);
			s_state.restarting = true;
			s_state.drawn = false; // o contador de quadros só volta com a imagem do jogo novo
			if (Emu.IsPaused())
				Emu.Resume();
			Emu.Restart();
			// se o jogo não voltar, não deixa um programa vazio aberto atrás do app
			QTimer::singleShot(20000, s_state.context, []() {
				if (!s_state.restarting)
					return;
				s_state.restarting = false;
				if (Emu.IsStopped())
				{
					AdvanceRetro::ReportError("O jogo não abriu de novo.");
					QuitApp();
				}
			});
		}
		else if (n == 1 && (cmd == "show" || cmd == "hide"))
		{
			s_state.hidden = (cmd == "hide");
			if (s_state.hidden && s_state.window && AdvanceRetro::IsEmbedded())
			{
				// as teclas apertadas vão ser soltas na janela do app: sem isto, ficariam presas no jogo na volta
				QEvent lost(QEvent::FocusOut);
				QCoreApplication::sendEvent(s_state.window, &lost);
				s_state.window->hide();
			}
			else if (!s_state.hidden)
			{
				ShowIfReady();
			}
			SendAck(cmd);
		}
		else if (n == 1 && cmd == "ping")
		{
			SendAck(cmd);
		}
		else if (n == 1 && cmd == "pads")
		{
			pad::reset(Emu.GetTitleID());
			SendAck(cmd);
		}
		else if ((n == 7 || (n == 3 && w[2] == "off")) && cmd == "input")
		{
			// sem "ack": chegam dezenas por segundo
			const auto player = ParseInt(w[1], 1, 4);
			const auto mask = n == 3 ? std::optional<int>(0) : ParseInt(w[2], 0, 65535);
			int axes[4] = {128, 128, 128, 128};
			bool ok = player && mask;
			for (size_t i = 3; ok && i < n; i++)
			{
				const auto v = ParseInt(w[i], 0, 255);
				ok = v.has_value();
				axes[i - 3] = v.value_or(128);
			}
			if (!ok)
				SendError(cmd, "botões inválidos");
			else
				s_remote[*player - 1] = n == 3 ? 0 : (REMOTE_ON | static_cast<u64>(*mask) | static_cast<u64>(axes[0]) << 16 | static_cast<u64>(axes[1]) << 24 |
													 static_cast<u64>(axes[2]) << 32 | static_cast<u64>(axes[3]) << 40);
		}
		else if (n == 1 && cmd == "screenshot")
		{
			g_user_asked_for_screenshot = true;
			SendAck(cmd);
		}
		else if (n == 5 && cmd == "bounds")
		{
			const auto x = ParseInt(w[1], -16384, 16384), y = ParseInt(w[2], -16384, 16384);
			const auto width = ParseInt(w[3], 1, 16384), height = ParseInt(w[4], 1, 16384);
			if (!x || !y || !width || !height)
			{
				SendError(cmd, "posição inválida");
				return;
			}
			s_state.bx = *x;
			s_state.by = *y;
			s_state.bw = *width;
			s_state.bh = *height;
			const bool first = !s_state.have_bounds;
			s_state.have_bounds = true;
			ApplyBounds();
			if (first)
				ShowIfReady();
			SendAck(cmd);
		}
		else if (n == 3 && cmd == "set" && w[1] == "speed")
		{
			// o RPCS3 não deixa o jogo mais lento; só tira o limite de quadros
			if (w[2] != "0" && w[2] != "100")
			{
				SendError(cmd, "valor fora do limite");
				return;
			}
			g_disable_frame_limit = (w[2] == "0");
			SendAck(cmd);
		}
		else if (n == 3 && cmd == "set")
		{
			const auto it = std::find_if(std::begin(SETTINGS), std::end(SETTINGS), [&](const Setting& s) { return s.key == w[1]; });
			if (it == std::end(SETTINGS))
			{
				SendError(cmd, "configuração desconhecida");
				return;
			}
			const auto value = ParseInt(w[2], it->min, it->max);
			if (!value)
			{
				SendError(cmd, "valor fora do limite");
				return;
			}
			it->apply(*value);
			s_chosen[it - std::begin(SETTINGS)] = *value;
			SendAck(cmd);
		}
		else
		{
			SendError(cmd, "comando desconhecido");
		}
	}

	// abre o canal e se identifica
	bool Connect()
	{
		// a senha vem do ambiente e sai dele logo depois (não passa para outros programas abertos pelo RPCS3)
		const QByteArray token = qgetenv("AR_IPC_TOKEN");
		qunsetenv("AR_IPC_TOKEN");
		if (token.isEmpty() || token.size() > 128 || !s_state.transport.Open(s_state.address))
			return false;
		s_state.connected.store(true, std::memory_order_release);
		Send("{\"ev\":\"hello\",\"token\":" + JsonString(token.toStdString()) + ",\"emu\":\"rpcs3\",\"version\":" +
			 JsonString(Shorten(rpcs3::get_version().to_string(), 60)) + ",\"embedded\":" + (AdvanceRetro::IsEmbedded() ? "true" : "false") +
			 ",\"proto\":" + std::to_string(PROTOCOL_VERSION) + "}");
		return true;
	}

	// o app fechou o canal (ou caiu): fecha o jogo, e o programa sai sozinho depois disso
	void OnChannelLost()
	{
		if (s_state.shutting_down.load())
			return;
		ar_log.warning("O canal com o app fechou; encerrando o jogo.");
		s_state.connected.store(false, std::memory_order_release);
		StopGame();
	}

	void ReaderThread()
	{
		std::string buffer;
		char chunk[1024];
		for (;;)
		{
			const int got = s_state.transport.Read(chunk, sizeof(chunk));
			if (got <= 0)
				break;
			buffer.append(chunk, static_cast<size_t>(got));
			size_t pos;
			bool bad = false;
			while ((pos = buffer.find('\n')) != std::string::npos)
			{
				std::string line = buffer.substr(0, pos);
				buffer.erase(0, pos + 1);
				if (!line.empty() && line.back() == '\r')
					line.pop_back();
				if (line.size() > MAX_LINE)
				{
					bad = true;
					break;
				}
				if (line.empty())
					continue;
				QMetaObject::invokeMethod(s_state.context, [line = std::move(line)]() { HandleCommand(line); }, Qt::QueuedConnection);
			}
			if (bad || buffer.size() > MAX_LINE)
			{
				ar_log.error("Linha grande demais no canal; fechando.");
				break;
			}
		}
		if (!s_state.shutting_down.load())
			QMetaObject::invokeMethod(s_state.context, []() { OnChannelLost(); }, Qt::QueuedConnection);
	}
}

namespace
{
	// Textos que aparecem por cima do jogo (salvar, carregar, teclado, troféus): o RPCS3 só os traz em inglês
	const std::unordered_map<std::string_view, const char*> TEXTS = {
		{"You have earned a bronze trophy.\n%0", "Você ganhou um troféu de bronze.\n%0"},
		{"You have earned a silver trophy.\n%0", "Você ganhou um troféu de prata.\n%0"},
		{"You have earned a gold trophy.\n%0", "Você ganhou um troféu de ouro.\n%0"},
		{"You have earned a platinum trophy.\n%0", "Você ganhou o troféu de platina!\n%0"},
		{"Precompiling shader interpreter variants.\nPlease wait...", "Preparando os efeitos de vídeo.\nAguarde..."},
		{"Shader Compilation", "Efeitos de vídeo"},
		{"Compiling PPU Modules", "Preparando o jogo"},
		{"Yes", "Sim"},
		{"No", "Não"},
		{"Back", "Voltar"},
		{"Hold to skip", "Segure para pular"},
		{"Save Dialog", "Jogos salvos"},
		{"Delete Save", "Apagar jogo salvo"},
		{"Load Save", "Carregar jogo salvo"},
		{"Save", "Salvar"},
		{"Enter", "Confirmar"},
		{"Space", "Espaço"},
		{"Backspace", "Apagar"},
		{"[Enter Text]", "[Digite o texto]"},
		{"[Enter Password]", "[Digite a senha]"},
		{"Select media", "Escolher arquivo"},
		{"Select photo to import", "Escolher a foto"},
		{"No media found.", "Nenhum arquivo encontrado."},
		{"Deny", "Recusar"},
		{"ERROR: Game data is corrupted. The application will continue.", "ERRO: os dados do jogo estão danificados. O jogo vai continuar."},
		{"ERROR: HDD boot game is corrupted. The application will continue.", "ERRO: o jogo instalado está danificado. O jogo vai continuar."},
		{"ERROR: Game data is corrupted. The application will be terminated.", "ERRO: os dados do jogo estão danificados. O jogo vai fechar."},
		{"ERROR: HDD boot game is corrupted. The application will be terminated.", "ERRO: o jogo instalado está danificado. O jogo vai fechar."},
		{"ERROR: Not enough available space. The application will continue.\nSpace needed: %0 KB", "ERRO: falta espaço no disco. O jogo vai continuar.\nEspaço necessário: %0 KB"},
		{"ERROR: Not enough available space. The application will be terminated.\nSpace needed: %0 KB", "ERRO: falta espaço no disco. O jogo vai fechar.\nEspaço necessário: %0 KB"},
		{"Directory name: %0", "Pasta: %0"},
		{"There has been an error!\n\nPlease remove the game data for this title.", "Aconteceu um erro!\n\nApague os dados instalados deste jogo."},
		{"There has been an error!\n\nPlease reinstall the HDD boot game.", "Aconteceu um erro!\n\nInstale o jogo de novo."},
		{"Not enough space to create HDD boot game.\nSpace Needed: %0 KB", "Falta espaço para instalar o jogo.\nEspaço necessário: %0 KB"},
		{"HDD boot game %0 is corrupt!", "O jogo instalado %0 está danificado!"},
		{"HDD boot game %0 could not be found!", "O jogo instalado %0 não foi encontrado!"},
		{"Error: %0", "Erro: %0"},
		{"Not enough space to create game data.\nSpace Needed: %0 KB", "Falta espaço para os dados do jogo.\nEspaço necessário: %0 KB"},
		{"The game data in %0 is corrupt!", "Os dados do jogo em %0 estão danificados!"},
		{"The game data in %0 could not be found!", "Os dados do jogo em %0 não foram encontrados!"},
		{"An error has occurred.\n(%0)", "Aconteceu um erro.\n(%0)"},
		{"No space left on device.\n(%0)", "O disco está cheio.\n(%0)"},
		{"The file does not exist.\n(%0)", "O arquivo não existe.\n(%0)"},
		{"On Screen Keyboard", "Teclado virtual"},
		{"Error - Save data corrupted", "Erro: o jogo salvo está danificado"},
		{"Error - Failed to save or load", "Erro: não foi possível salvar ou carregar"},
		{"Error - Save data cannot be found", "Erro: o jogo salvo não foi encontrado"},
		{"Error - Insufficient free space\n\nSpace needed: %0 KB", "Erro: falta espaço no disco\n\nEspaço necessário: %0 KB"},
		{"There is no saved data.", "Nenhum jogo salvo."},
		{"New Saved Data", "Novo jogo salvo"},
		{"Select to create a new entry", "Escolha para criar um novo"},
		{"Do you want to save this data?", "Quer salvar?"},
		{"Do you really want to delete this data?\n\n%0", "Quer mesmo apagar?\n\n%0"},
		{"Successfully removed data!\n\n%0", "Apagado!\n\n%0"},
		{"Delete this data?\n\n%0", "Apagar?\n\n%0"},
		{"Do you want to save this data?\n\n%0", "Quer salvar?\n\n%0"},
		{"Load this data?\n\n%0", "Carregar?\n\n%0"},
		{"Do you want to overwrite the saved data?\n\n%0", "Quer salvar por cima deste?\n\n%0"},
		{"Saving...", "Salvando..."},
		{"Loading...", "Carregando..."},
		{"Progress:", "Andamento:"},
		{"Progress: analyzing...", "Andamento: analisando..."},
		{"remaining", "restantes"},
		{"done", "pronto"},
		{"file", "arquivo"},
		{"module", "parte"},
		{"of", "de"},
		{"Please wait", "Aguarde"},
		{"Stopping. Please wait...", "Fechando. Aguarde..."},
		{"Scanning PPU Executable...", "Lendo o jogo..."},
		{"Analyzing PPU Executable...", "Analisando o jogo..."},
		{"Scanning PPU Modules...", "Lendo o jogo..."},
		{"Loading PPU Modules...", "Carregando o jogo..."},
		{"Compiling PPU Modules...", "Preparando o jogo..."},
		{"Linking PPU Modules...", "Preparando o jogo..."},
		{"Applying PPU Code...", "Preparando o jogo..."},
		{"Building SPU Cache...", "Preparando o jogo..."},
		{"Resuming...!", "Continuando..."},
		{"The PS3 application has likely crashed, you can close it.", "O jogo parece ter travado. Pode sair dele pelo menu (Esc)."},
		{"Audio muted", "Som desligado"},
		{"Audio unmuted", "Som ligado"},
	};

	class PortugueseTexts final : public QTranslator
	{
	public:
		using QTranslator::QTranslator;
		bool isEmpty() const override { return false; }
		QString translate(const char* context, const char* text, const char*, int) const override
		{
			if (!context || !text || std::string_view(context) != "localized_emu")
				return {};
			const auto it = TEXTS.find(text);
			return it == TEXTS.end() ? QString() : QString::fromUtf8(it->second);
		}
	};

	// Botões escolhidos no app: uma linha por botão, "key|Cross|X" (teclado) ou "pad|Cross|South" (controle). O app grava o
	// arquivo; aqui só entra o que é um botão do PS3 e um nome curto
	std::string ChosenButtons(std::string_view kind)
	{
		static constexpr std::string_view BUTTONS[] = {"Left Stick Left", "Left Stick Down", "Left Stick Right", "Left Stick Up", "Right Stick Left", "Right Stick Down",
			"Right Stick Right", "Right Stick Up", "Start", "Select", "Square", "Cross", "Circle", "Triangle", "Left", "Down", "Right", "Up", "R1", "R2", "R3", "L1", "L2", "L3"};
		std::string out;
		const fs::file file(rpcs3::utils::get_input_config_root() + "AdvanceRetro-botoes.txt", fs::read);
		if (!file || file.size() > 8192)
			return out;
		const std::string text = file.to_string();
		for (size_t pos = 0; pos < text.size();)
		{
			const size_t end = std::min(text.find('\n', pos), text.size());
			std::string_view line(text.data() + pos, end - pos);
			pos = end + 1;
			if (!line.empty() && line.back() == '\r')
				line.remove_suffix(1);
			const size_t a = line.find('|'), b = a == umax ? a : line.find('|', a + 1);
			if (b == umax || line.substr(0, a) != kind)
				continue;
			const std::string_view button = line.substr(a + 1, b - a - 1), name = line.substr(b + 1);
			if (name.size() > 40 || std::find(std::begin(BUTTONS), std::end(BUTTONS), button) == std::end(BUTTONS))
				continue;
			out += "    " + std::string(button) + ": " + JsonString(name) + "\n";
		}
		return out;
	}
}

void AdvanceRetro::TakeArguments(int& argc, char** argv)
{
	int out = 1;
	for (int i = 1; i < argc; i++)
	{
		const std::string_view arg = argv[i];
		if (arg == "--ar-ipc" && i + 1 < argc)
		{
			s_state.address = argv[++i];
			s_state.requested = !s_state.address.empty();
		}
		else if (arg == "--ar-parent" && i + 1 < argc)
		{
			bool ok = false;
			const qulonglong handle = QString::fromLatin1(argv[++i]).toULongLong(&ok, 10);
			s_state.parent = ok ? static_cast<quintptr>(handle) : 0;
		}
		else
		{
			argv[out++] = argv[i];
		}
	}
	if (out < argc)
	{
		argc = out;
		argv[argc] = nullptr;
	}
}

bool AdvanceRetro::IsActive()
{
	return s_state.requested;
}

bool AdvanceRetro::IsEmbedded()
{
	return s_state.requested && s_state.parent != 0;
}

void AdvanceRetro::Start(gui_application* app)
{
	if (!s_state.requested || s_state.connected.load() || !app)
		return;

	if (!Connect())
	{
		ar_log.error("Não foi possível conectar ao app; seguindo na janela do RPCS3.");
		s_state.requested = false;
		return;
	}

	s_state.context = new QObject(app);
	QCoreApplication::installTranslator(new PortugueseTexts(app));
	QGuiApplication::setQuitOnLastWindowClosed(false); // ao reiniciar, a janela do jogo fecha e abre de novo: isso não é sair

	QObject::connect(app, &gui_application::OnEmulatorReady, s_state.context, []() { SendState("starting"); });
	QObject::connect(app, &gui_application::OnEmulatorRun, s_state.context, [](bool) {
		if (s_state.restarting)
			ReapplySettings();
		s_state.restarting = false;
		SendState("running");
	});
	QObject::connect(app, &gui_application::OnEmulatorResume, s_state.context, [](bool) { SendState("running"); });
	QObject::connect(app, &gui_application::OnEmulatorPause, s_state.context, []() { SendState("paused"); });
	QObject::connect(app, &gui_application::OnEmulatorStop, s_state.context, []() { SendState("uninitialized"); });
	QObject::connect(app, &QCoreApplication::aboutToQuit, s_state.context, []() { Shutdown(); });

	s_state.last_perf = std::chrono::steady_clock::now();
	s_state.perf_timer = new QTimer(s_state.context);
	s_state.perf_timer->setInterval(1000);
	QObject::connect(s_state.perf_timer, &QTimer::timeout, s_state.context, []() { Tick(); });
	s_state.perf_timer->start();

	s_state.reader = std::thread(ReaderThread);
	ar_log.success("Modo integrado ligado%s.", IsEmbedded() ? " (dentro da janela do app)" : "");
}

void AdvanceRetro::Shutdown()
{
	if (s_state.shutting_down.exchange(true) || !s_state.context)
		return;
	Send("{\"ev\":\"bye\"}");
	s_state.connected.store(false, std::memory_order_release);
	s_state.transport.CancelRead();
	if (s_state.reader.joinable())
		s_state.reader.join();
	s_state.transport.Close();
	s_state.perf_timer->stop();
	s_state.context->deleteLater(); // leva junto o timer e as conexões (estamos dentro de um aviso dele)
	s_state.context = nullptr;
}

void AdvanceRetro::PreparePads()
{
	if (!IsActive())
		return;
	const std::string dir = rpcs3::utils::get_input_config_dir();
	if (fs::is_file(dir + g_cfg_input_configs.default_config + ".yml"))
		return;

	std::string yml;
	u32 players = 0;
#ifdef HAVE_SDL3
	// Xbox, DualShock 4, DualSense, Switch Pro e outros, por USB ou Bluetooth, na ordem em que o sistema mostra
	if (const std::shared_ptr<PadHandlerBase> sdl = pad_thread::GetHandler(pad_handler::sdl); sdl && sdl->Init())
	{
		for (const pad_list_entry& device : sdl->list_devices())
		{
			if (device.is_buddy_only || players >= 4)
				continue;
			// só o botão PS chama o menu: de fábrica, Select + Start juntos também chamavam, e essa combinação é do app
			yml += fmt::format("Player %d Input:\n  Handler: SDL\n  Device: %s\n  Config:\n    PS Button: Guide\n", ++players, JsonString(device.name)) + ChosenButtons("pad");
		}
	}
#endif
	// o teclado é do jogador 1: sozinho ou junto com o controle dele
	if (players == 0)
		yml += "Player 1 Input:\n  Handler: Keyboard\n  Device: Keyboard\n  Config:\n    PS Button: \"\"\n" + ChosenButtons("key");
	else
		yml += fmt::format("Player 7 Input:\n  Handler: Keyboard\n  Device: Keyboard\n  Config:\n    PS Button: \"\"\n    Device Class Type: %d\n", static_cast<u32>(CELL_PAD_FAKE_TYPE_COPILOT_1)) + ChosenButtons("key");

	if (!fs::create_path(dir) && fs::g_tls_error != fs::error::exist)
		return;
	if (fs::write_file(dir + "AdvanceRetro.yml", fs::rewrite, yml))
	{
		g_input_config_override = "AdvanceRetro";
		ar_log.notice("Controles ligados: %d", players);
	}
}

// na ordem do protocolo: ✕ □ SELECT START ↑ ↓ ← → ○ △ L1 R1 L2 R2 L3 R3
static constexpr std::array<std::pair<u32, u32>, 16> REMOTE_BUTTONS = {{
	{CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_CROSS}, {CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_SQUARE},
	{CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_SELECT}, {CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_START},
	{CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_UP}, {CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_DOWN},
	{CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_LEFT}, {CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_RIGHT},
	{CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_CIRCLE}, {CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_TRIANGLE},
	{CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_L1}, {CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_R1},
	{CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_L2}, {CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_R2},
	{CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_L3}, {CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_R3},
}};

void AdvanceRetro::ConnectRemotePads(const std::array<std::shared_ptr<Pad>, CELL_PAD_MAX_PORT_NUM>& pads)
{
	for (usz i = 0; i < s_remote.size(); i++)
	{
		const std::shared_ptr<Pad>& pad = pads[i];
		// só o lugar vazio: com um controle de verdade ali, os botões dos dois se somam
		if (!pad || pad->m_pad_handler != pad_handler::null || pad->ldd)
			continue;
		const bool on = (s_remote[i].load() & REMOTE_ON) != 0;
		if (on && !pad->is_connected())
		{
			pad->Init(CELL_PAD_STATUS_CONNECTED | CELL_PAD_STATUS_ASSIGN_CHANGES,
				CELL_PAD_CAPABILITY_PS3_CONFORMITY | CELL_PAD_CAPABILITY_PRESS_MODE | CELL_PAD_CAPABILITY_HP_ANALOG_STICK | CELL_PAD_CAPABILITY_ACTUATOR | CELL_PAD_CAPABILITY_SENSOR_MODE,
				CELL_PAD_DEV_TYPE_STANDARD, CELL_PAD_PCLASS_TYPE_STANDARD, 0, 0, 0, 50);
			pad->m_buttons.clear();
			for (const auto& [offset, code] : REMOTE_BUTTONS)
				pad->m_buttons.emplace_back(offset, std::vector<std::set<u32>>{}, code);
			constexpr std::array<u32, 4> sticks = {CELL_PAD_BTN_OFFSET_ANALOG_LEFT_X, CELL_PAD_BTN_OFFSET_ANALOG_LEFT_Y, CELL_PAD_BTN_OFFSET_ANALOG_RIGHT_X, CELL_PAD_BTN_OFFSET_ANALOG_RIGHT_Y};
			for (usz k = 0; k < sticks.size(); k++)
				pad->m_sticks[k] = AnalogStick(sticks[k], {}, {});
			pad->m_sensors[0] = AnalogSensor(CELL_PAD_BTN_OFFSET_SENSOR_X, 0, 0, 0, DEFAULT_MOTION_X);
			pad->m_sensors[1] = AnalogSensor(CELL_PAD_BTN_OFFSET_SENSOR_Y, 0, 0, 0, DEFAULT_MOTION_Y);
			pad->m_sensors[2] = AnalogSensor(CELL_PAD_BTN_OFFSET_SENSOR_Z, 0, 0, 0, DEFAULT_MOTION_Z);
			pad->m_sensors[3] = AnalogSensor(CELL_PAD_BTN_OFFSET_SENSOR_G, 0, 0, 0, DEFAULT_MOTION_G);
			ar_log.notice("Jogador %d entrou de longe", i + 1);
			Send("{\"ev\":\"player\",\"player\":" + std::to_string(i + 1) + ",\"on\":true}");
		}
		else if (!on && pad->is_connected())
		{
			pad->m_port_status &= ~CELL_PAD_STATUS_CONNECTED;
			pad->m_port_status |= CELL_PAD_STATUS_ASSIGN_CHANGES;
			Send("{\"ev\":\"player\",\"player\":" + std::to_string(i + 1) + ",\"on\":false}");
		}
	}
}

u32 AdvanceRetro::CountRemotePads()
{
	return static_cast<u32>(std::count_if(s_remote.begin(), s_remote.end(), [](const auto& v) { return (v.load() & REMOTE_ON) != 0; }));
}

void AdvanceRetro::ApplyRemoteInput(const std::array<std::shared_ptr<Pad>, CELL_PAD_MAX_PORT_NUM>& pads)
{
	for (usz i = 0; i < s_remote.size(); i++)
	{
		const u64 v = s_remote[i].load();
		const std::shared_ptr<Pad>& pad = pads[i];
		if (!(v & REMOTE_ON) || !pad || !pad->is_connected())
			continue;
		for (usz k = 0; k < REMOTE_BUTTONS.size(); k++)
		{
			if (!(v >> k & 1))
				continue;
			for (ButtonExternal& button : pad->m_buttons_external)
			{
				if (button.m_offset == REMOTE_BUTTONS[k].first && button.m_outKeyCode == REMOTE_BUTTONS[k].second)
				{
					button.m_pressed = true;
					button.m_value = 255;
				}
			}
		}
		// alavanca parada não mexe na de quem está no PC
		for (usz k = 0; k < pad->m_sticks_external.size(); k++)
		{
			if (const u16 value = v >> (16 + k * 8) & 0xff; value != 128)
				pad->m_sticks_external[k].m_value = value;
		}
	}
}

bool AdvanceRetro::PressPsButton()
{
	if (!IsActive() || !s_state.connected.load())
		return false;
	Send("{\"ev\":\"escape\"}"); // o mesmo que o Esc: abre o menu do app
	return true;
}

bool AdvanceRetro::IsRestarting()
{
	return s_state.restarting;
}

void AdvanceRetro::AttachDisplay(QWindow* window)
{
	if (!window || !IsEmbedded() || !s_state.context)
		return;
	s_state.window = window;
	s_state.drawn = false; // aparece no primeiro quadro
	QObject::connect(window, &QObject::destroyed, s_state.context, [window]() {
		if (s_state.window == window)
			s_state.window = nullptr;
	});

	// a janela do app vira a "mãe" da janela do jogo; o Qt não toma posse dela (não fecha nem apaga a janela do app)
	if (!s_state.foreign_parent)
		s_state.foreign_parent = QWindow::fromWinId(static_cast<WId>(s_state.parent));
	if (!s_state.foreign_parent)
	{
		ar_log.error("Janela do app inválida; o jogo abre na janela do RPCS3.");
		s_state.parent = 0;
		return;
	}
	window->setMinimumSize(QSize(1, 1));
	window->setFlags(window->flags() | Qt::FramelessWindowHint);
	window->setParent(s_state.foreign_parent);
	// sem create() aqui: no Vulkan a janela já existe, e no OpenGL o RPCS3 escolhe o formato antes de criar
	ApplyBounds();
	ApplyCursor();
}

bool AdvanceRetro::ShowDisplay()
{
	if (!IsEmbedded())
		return false;
	s_state.drawn = true;
	ShowIfReady();
	return true;
}

void AdvanceRetro::CountFrame()
{
	s_state.frames.fetch_add(1, std::memory_order_relaxed);
}

bool AdvanceRetro::HandleEvent(QEvent* event)
{
	if (!IsActive() || !event || !s_state.connected.load())
		return false;
	const auto send_key = [](int number) { Send("{\"ev\":\"key\",\"key\":\"F" + std::to_string(number) + "\"}"); };
	switch (event->type())
	{
	case QEvent::KeyPress:
	case QEvent::KeyRelease:
	{
		// Esc (menu do app) e F1 a F12 (sair, tela cheia...) vão para o app; as outras teclas são do jogo
		const QKeyEvent* key = static_cast<QKeyEvent*>(event);
		const bool function_key = key->key() >= Qt::Key_F1 && key->key() <= Qt::Key_F12;
		if (key->key() != Qt::Key_Escape && !function_key)
			return false;
		if (event->type() == QEvent::KeyPress && !key->isAutoRepeat())
		{
			if (function_key)
				send_key(key->key() - Qt::Key_F1 + 1);
			else
				Send("{\"ev\":\"escape\"}");
		}
		return true;
	}
	case QEvent::MouseButtonDblClick:
	{
		if (!IsEmbedded() || static_cast<QMouseEvent*>(event)->button() != Qt::LeftButton)
			return false;
		send_key(11); // clique duplo: tela cheia do app
		return true;
	}
	case QEvent::Close:
	{
		if (!IsEmbedded() || s_state.stopping)
			return false;
		send_key(10); // Alt+F4 no jogo: quem decide é o app
		static_cast<QCloseEvent*>(event)->ignore();
		return true;
	}
	default:
		return false;
	}
}

bool AdvanceRetro::ReportError(std::string_view text)
{
	if (!IsActive())
		return false;
	// erro logo ao abrir (falta o Vulkan, por exemplo): o canal ainda não existia
	if (!s_state.connected.load() && !s_state.context)
		Connect();
	// só a primeira parte: o RPCS3 junta memória, data e versão depois de uma linha em branco
	std::string first(text.substr(0, text.find("\n\nThread id")));
	// alguns textos vêm em HTML
	const QString clean = QString::fromStdString(first).replace(QRegularExpression(QStringLiteral("<[^>]*>")), QStringLiteral(" ")).simplified();
	ar_log.error("Erro mandado ao app: %s", clean.toStdString());
	Send("{\"ev\":\"error\",\"cmd\":\"aviso\",\"message\":" + JsonString(Shorten(clean.toStdString(), 180)) + "}");
	return true;
}
