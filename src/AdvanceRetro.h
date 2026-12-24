// SPDX-FileCopyrightText: 2026 AdvanceRetro
// SPDX-License-Identifier: GPL-2.0-or-later

// AdvanceRetro: modo integrado do PS3. O jogo é desenhado dentro da janela do AdvanceRetro (janela filha) e o app controla
// o emulador por um canal local (named pipe no Windows, socket Unix nos outros sistemas). É o mesmo canal do PS2 próprio.
//
// Linha de comando (sempre junto com --no-gui):
//   --ar-ipc <endereço>   endereço do canal criado pelo app (obrigatório para o modo integrado)
//   --ar-parent <número>  janela do app onde o jogo é desenhado (opcional; sem ele o RPCS3 usa a própria janela)
// A senha de uso único vem na variável de ambiente AR_IPC_TOKEN (nunca na linha de comando).
//
// Protocolo (linhas UTF-8, no máximo 4 KB):
//   app → emulador: pause | resume | stop | reset | show | hide | ping | screenshot | bounds X Y W H
//                   | set scale 25..800 (resolução em %, 100 = a do PS3) | set volume 0..100 | set vsync 0|1
//                   | set stretch 0|1 (estica a imagem) | set upscaler 0..2 (vizinho mais próximo, bilinear, FSR) | set sharpen 0..100
//                   | pads (confere de novo os controles ligados)
//                   | input JOGADOR BOTOES LX LY RX RY (quem joga de longe: 16 botões num número, alavancas 0..255 com o
//                   centro em 128; sem resposta) | input JOGADOR off (saiu)
//                   | set show_fps 0|1 | set speed 0|100 (0 = sem limite) | set cursor 0|1 (seta do mouse)
//   emulador → app: JSON por linha: hello, state (com o código do jogo), perf, progress (preparando o jogo), escape,
//                   key (F1 a F12), player (quem joga de longe entrou ou saiu do console), ack, error, bye

#pragma once

#include <array>
#include <memory>
#include <string>
#include <string_view>

#include "Emu/Io/pad_types.h"

class QEvent;
class QWindow;
class gui_application;

namespace AdvanceRetro
{
	// Tira da linha de comando o que é nosso, antes de o RPCS3 ler o resto. Chamar no começo do programa
	void TakeArguments(int& argc, char** argv);

	// O app pediu o modo integrado (veio --ar-ipc)?
	bool IsActive();

	// O jogo deve ser desenhado dentro da janela do app (veio --ar-parent)?
	bool IsEmbedded();

	// Conecta ao canal e manda o "hello". Chamar com a interface pronta e antes de abrir o jogo
	void Start(gui_application* app);

	// Manda o "bye" e fecha o canal
	void Shutdown();

	// O jogo está reiniciando: ele encerra sozinho no meio do caminho, e o RPCS3 não pode fechar o programa por isso
	bool IsRestarting();

	// Antes de o RPCS3 ler a configuração dos controles: usa os que estiverem ligados, sem a pessoa precisar configurar.
	// Quem já configurou os controles pelo próprio RPCS3 fica como está
	void PreparePads();

	// Botão PS do controle: quem abre o menu é o app. Devolve false fora do modo integrado (aí abre o do RPCS3)
	bool PressPsButton();

	// Quem joga de longe: põe um controle no lugar vazio do jogador e soma os botões dele aos do PC. Chamadas pela thread
	// dos controles, com a trava deles
	void ConnectRemotePads(const std::array<std::shared_ptr<Pad>, CELL_PAD_MAX_PORT_NUM>& pads);
	void ApplyRemoteInput(const std::array<std::shared_ptr<Pad>, CELL_PAD_MAX_PORT_NUM>& pads);
	u32 CountRemotePads();

	// A janela do jogo foi criada: vira filha da janela do app e segue os comandos de posição
	void AttachDisplay(QWindow* window);

	// O emulador quer mostrar a janela do jogo. Devolve true se o modo integrado cuida disso
	bool ShowDisplay();

	// Um quadro foi mostrado (chamado pela thread de vídeo)
	void CountFrame();

	// Tecla, clique duplo ou fechar na janela do jogo. Devolve true se o modo integrado tratou
	bool HandleEvent(QEvent* event);

	// Erro que o RPCS3 mostraria numa janela própria. No modo integrado vai para o app. Devolve true se foi tratado
	bool ReportError(std::string_view text);
}
