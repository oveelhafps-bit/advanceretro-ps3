#!/usr/bin/env python3
"""Coloca o modo integrado do AdvanceRetro no RPCS3. Uso: python3 ps3/aplicar.py <pasta do RPCS3>

Copia src/AdvanceRetro.{h,cpp} e põe os ganchos. Cada gancho precisa achar o trecho exato uma vez só: se o RPCS3 mudou,
para com aviso em vez de aplicar pela metade. Rodar de novo na mesma pasta não faz nada.
"""
import os
import sys

AQUI = os.path.dirname(os.path.abspath(__file__))
INC = '#include "AdvanceRetro.h"\n'

# arquivo, trecho original, trecho novo
GANCHOS = [
    # linha de comando: tira os nossos argumentos antes de o RPCS3 ler os dele
    ('rpcs3/rpcs3.cpp', '#include "headless_application.h"\n', '#include "headless_application.h"\n' + INC),
    ('rpcs3/rpcs3.cpp', '	s_argv0 = argv[0]; // Save for report_fatal_error\n',
     '	s_argv0 = argv[0]; // Save for report_fatal_error\n	AdvanceRetro::TakeArguments(argc, argv);\n'),
    # o canal abre com a interface pronta e antes de abrir o jogo
    ('rpcs3/rpcs3.cpp', '	if (parser.isSet(arg_installfw) || parser.isSet(arg_installpkg))\n	{\n		if (auto gui_app',
     '	AdvanceRetro::Start(qobject_cast<gui_application*>(app.data()));\n\n'
     '	if (parser.isSet(arg_installfw) || parser.isSet(arg_installpkg))\n	{\n		if (auto gui_app'),
    # erro fatal: vai para o app, e o programa fecha (uma janela solta ficaria escondida atrás do app)
    ('rpcs3/rpcs3.cpp', '	std::string buf;\n\n	if (!s_is_error_launch)\n',
     '	if (!s_is_error_launch && AdvanceRetro::ReportError(_text))\n	{\n#ifdef _WIN32\n		ExitProcess(1);\n#else\n		std::_Exit(1);\n#endif\n	}\n\n'
     '	std::string buf;\n\n	if (!s_is_error_launch)\n'),
    # instalar o firmware sem janela (--headless --installfw): o RPCS3 terminava com um erro fatal na saída
    ('rpcs3/rpcs3.cpp', '				main_window::InstallPackages(nullptr, {parser.value(installpkg_option)});\n			}\n\n			return 0;\n',
     '				main_window::InstallPackages(nullptr, {parser.value(installpkg_option)});\n			}\n\n			Emu.Quit(true);\n			return 0;\n'),
    # janela do jogo
    ('rpcs3/rpcs3qt/gui_application.cpp', '#include "gui_application.h"\n', '#include "gui_application.h"\n#include "../AdvanceRetro.h"\n'),
    ('rpcs3/rpcs3qt/gui_application.cpp', '	m_game_window = frame;\n	ensure(m_game_window);\n',
     '	m_game_window = frame;\n	ensure(m_game_window);\n	AdvanceRetro::AttachDisplay(m_game_window);\n'),
    # sem a janela de boas-vindas: ela ficaria na frente do jogo, e o app já explica o que falta
    ('rpcs3/rpcs3qt/gui_application.cpp', '	if (m_gui_settings->GetValue(gui::ib_show_welcome).toBool())\n',
     '	if (!AdvanceRetro::IsActive() && m_gui_settings->GetValue(gui::ib_show_welcome).toBool())\n'),
    # nem o aviso de que não é a versão oficial, em inglês e na frente do jogo: o app diz de onde o PS3 dele vem. Aberto por
    # fora do app, o aviso continua
    ('rpcs3/rpcs3qt/gui_application.cpp', '	if (!rpcs3::is_release_build() && !rpcs3::is_local_build())\n	{\n		steps->push_back',
     '	if (!AdvanceRetro::IsActive() && !rpcs3::is_release_build() && !rpcs3::is_local_build())\n	{\n		steps->push_back'),
    ('rpcs3/rpcs3qt/gui_application.cpp', '		// Close rpcs3 if closed in no-gui mode\n',
     '		if (!force_quit && AdvanceRetro::IsRestarting())\n		{\n			return false;\n		}\n\n		// Close rpcs3 if closed in no-gui mode\n'),
    # jogo que não fecha: sem a janela de pergunta, espera mais 10 segundos e fecha
    ('rpcs3/rpcs3qt/gui_application.cpp', '		if (!closed_successfully)\n		{\n			report_fatal_error(terminate_message);\n		}\n',
     '		if (!closed_successfully)\n		{\n			report_fatal_error(terminate_message);\n		}\n\n'
     '		if (AdvanceRetro::IsActive())\n		{\n			Emu.CallFromMainThread([closed_successfully, terminate_message]()\n			{\n'
     '				QTimer::singleShot(10000, qApp, [closed_successfully, terminate_message]()\n				{\n'
     '					if (!*closed_successfully) report_fatal_error(terminate_message);\n				});\n			}, nullptr, false);\n			return;\n		}\n'),
    ('rpcs3/rpcs3qt/gs_frame.cpp', '#include "gs_frame.h"\n', '#include "gs_frame.h"\n#include "../AdvanceRetro.h"\n'),
    ('rpcs3/rpcs3qt/gs_frame.cpp', '	m_hide_mouse_idletime = m_gui_settings->GetValue(gui::gs_hideMouseIdleTime).toUInt();\n',
     '	m_hide_mouse_idletime = m_gui_settings->GetValue(gui::gs_hideMouseIdleTime).toUInt();\n\n'
     '	if (AdvanceRetro::IsActive())\n	{\n		// atalhos e seta do mouse são do app\n		m_disable_kb_hotkeys = true;\n		m_hide_mouse_after_idletime = false;\n	}\n'),
    ('rpcs3/rpcs3qt/gs_frame.cpp', 'void gs_frame::toggle_fullscreen()\n{\n',
     'void gs_frame::toggle_fullscreen()\n{\n	if (AdvanceRetro::IsEmbedded())\n	{\n		return; // tela cheia é do app\n	}\n\n'),
    ('rpcs3/rpcs3qt/gs_frame.cpp', '	Emu.CallFromMainThread([this]()\n	{\n		QWindow::show();\n',
     '	Emu.CallFromMainThread([this]()\n	{\n		if (AdvanceRetro::ShowDisplay())\n		{\n			return;\n		}\n\n		QWindow::show();\n'),
    ('rpcs3/rpcs3qt/gs_frame.cpp', '	++m_frames;\n', '	++m_frames;\n	AdvanceRetro::CountFrame();\n'),
    ('rpcs3/rpcs3qt/gs_frame.cpp', 'bool gs_frame::event(QEvent* ev)\n{\n',
     'bool gs_frame::event(QEvent* ev)\n{\n	if (AdvanceRetro::HandleEvent(ev))\n	{\n		return true;\n	}\n\n'),
    ('rpcs3/rpcs3qt/gs_frame.cpp', '		if (m_gui_settings->GetValue(gui::ib_confirm_exit).toBool())\n',
     '		if (!AdvanceRetro::IsActive() && m_gui_settings->GetValue(gui::ib_confirm_exit).toBool())\n'),
    # controles
    ('rpcs3/Input/pad_thread.cpp', '#include "pad_thread.h"\n', '#include "pad_thread.h"\n#include "../AdvanceRetro.h"\n'),
    ('rpcs3/Input/pad_thread.cpp', '	g_cfg_input_configs.load();\n', '	g_cfg_input_configs.load();\n	AdvanceRetro::PreparePads();\n'),
    ('rpcs3/Input/pad_thread.cpp', '			{\n				open_home_menu();\n', '			{\n				if (!AdvanceRetro::PressPsButton())\n					open_home_menu();\n'),
    # quem joga de longe: entra no lugar vazio, e os botões dele se somam aos do PC
    ('rpcs3/Input/pad_thread.cpp', '	std::lock_guard lock(pad::g_pad_mutex);\n\n	for (auto& pad : m_pads)\n	{\n		if (!pad || !pad->is_connected())\n',
     '	std::lock_guard lock(pad::g_pad_mutex);\n	AdvanceRetro::ConnectRemotePads(m_pads);\n\n	for (auto& pad : m_pads)\n	{\n		if (!pad || !pad->is_connected())\n'),
    ('rpcs3/Input/pad_thread.cpp', '0.0f, 255.0f)));\n		}\n	}\n}\n\nvoid pad_thread::update_pad_states()\n',
     '0.0f, 255.0f)));\n		}\n	}\n\n	AdvanceRetro::ApplyRemoteInput(m_pads);\n}\n\nvoid pad_thread::update_pad_states()\n'),
    ('rpcs3/Input/pad_thread.cpp', '		m_info.now_connect = connected_devices + num_ldd_pad;\n', '		m_info.now_connect = connected_devices + num_ldd_pad + AdvanceRetro::CountRemotePads();\n'),
    # na configuração, a vírgula separa as teclas: sem um nome, ela mesma não podia ser escolhida
    ('rpcs3/Input/keyboard_pad_handler.cpp', '	if (keyName == "Alt") return Qt::Key_Alt;\n', '	if (keyName == "Comma") return Qt::Key_Comma; // AdvanceRetro\n	if (keyName == "Alt") return Qt::Key_Alt;\n'),
    # janela do jogo com imagem própria dentro da do app: o Windows só deixa se o programa disser que conhece o Windows 8 ou mais novo
    ('rpcs3/rpcs3.manifest', '</assembly>', '''  <compatibility xmlns="urn:schemas-microsoft-com:compatibility.v1">
    <application>
      <supportedOS Id="{4a2f28e3-53b9-4441-ba9c-d69d4a4a6e38}"/>
      <supportedOS Id="{1f676c76-80e1-4239-95bb-83d0f6d0da78}"/>
      <supportedOS Id="{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}"/>
    </application>
  </compatibility>
</assembly>'''),
    # arquivos de compilação
    ('rpcs3/rpcs3.vcxproj', '    <ClCompile Include="main_application.cpp" />\n',
     '    <ClCompile Include="main_application.cpp" />\n    <ClCompile Include="AdvanceRetro.cpp" />\n'),
    ('rpcs3/rpcs3qt/CMakeLists.txt', '    ../rpcs3_version.cpp\n', '    ../rpcs3_version.cpp\n    ../AdvanceRetro.cpp\n'),
]


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    raiz = sys.argv[1]
    if not os.path.isfile(os.path.join(raiz, 'rpcs3', 'rpcs3.cpp')):
        sys.exit(f'{raiz} não parece o código do RPCS3')
    if os.path.exists(os.path.join(raiz, 'rpcs3', 'AdvanceRetro.cpp')):
        print('já aplicado')
        return
    textos, erros = {}, []
    for arq, velho, novo in GANCHOS:
        if arq not in textos:
            with open(os.path.join(raiz, arq), encoding='utf-8', newline='') as f:
                t = f.read()
            textos[arq] = [t.replace('\r\n', '\n'), '\r\n' in t, t.startswith('\ufeff')]
        n = textos[arq][0].count(velho)
        if n != 1:
            erros.append(f'{arq}: o trecho "{velho.strip().splitlines()[0]}" apareceu {n} vezes (esperado: 1)')
            continue
        textos[arq][0] = textos[arq][0].replace(velho, novo)
    if erros:
        sys.exit('O RPCS3 mudou e os ganchos precisam de revisão:\n  ' + '\n  '.join(erros))
    for arq, (t, crlf, _bom) in textos.items():
        with open(os.path.join(raiz, arq), 'w', encoding='utf-8', newline='') as f:
            f.write(t.replace('\n', '\r\n') if crlf else t)
    for nome in ('AdvanceRetro.h', 'AdvanceRetro.cpp'):
        with open(os.path.join(AQUI, 'src', nome), encoding='utf-8') as f:
            t = f.read()
        with open(os.path.join(raiz, 'rpcs3', nome), 'w', encoding='utf-8', newline='') as f:
            f.write(t)
    print(f'aplicado: {len(GANCHOS)} ganchos em {len(textos)} arquivos')


main()
