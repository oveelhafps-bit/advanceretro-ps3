// O emulador compilado, com o modo integrado, dentro de uma janela do Electron, sem placa de vídeo. O "jogo" é um programa
// livre que vem no código do RPCS3 (bin/test). Variáveis:
//   RPCS3 = o programa compilado; FONTE = o código do RPCS3; QT_DIR = pasta do Qt (só no Linux); SAIDA = pasta das fotos
//   ELF = programa de teste (gs_gcm_cube.elf, gs_gcm_tetris.elf...); MODO = teclas | camada | pausado | queda (testes curtos)
// Linux: xvfb-run -a -s "-screen 0 1000x640x24" electron --no-sandbox teste/janela.cjs (pede imagemagick e xdotool)
// Windows: electron teste\janela.cjs. O teste escreve a configuração na pasta do emulador: use uma cópia.
const { app, BrowserWindow } = require('electron'); const { spawn, execFileSync } = require('child_process'); const fs = require('fs'), path = require('path');
const net = require('net'), os = require('os'), crypto = require('crypto');
const WIN = process.platform === 'win32';

// o lado do app no canal: uma conexão só, e a primeira linha tem de ser o "hello" com a senha certa
function createSession({ onEvent, onClose }) {
  const id = crypto.randomUUID(), token = crypto.randomBytes(24).toString('hex'), address = WIN ? `\\\\.\\pipe\\advanceretro-${id}` : path.join(os.tmpdir(), `advanceretro-${id}.sock`);
  let sock = null, pronto = false, oi; const ready = new Promise(r => { oi = r; });
  const srv = net.createServer(s => {
    if (sock) return s.destroy(); sock = s; s.setEncoding('utf8'); let b = '';
    s.on('data', d => { b += d; let i; while ((i = b.indexOf('\n')) >= 0) { const e = JSON.parse(b.slice(0, i)); b = b.slice(i + 1); if (pronto) onEvent(e); else if (e.ev === 'hello' && e.token === token) { pronto = true; delete e.token; oi(e); } else s.destroy(); } });
    s.on('error', () => {}); s.on('close', () => { pronto = false; onClose('desconectou'); });
  }); srv.listen(address);
  return { address, token, ready, raw: l => { if (pronto) sock.write(l + '\n'); }, close: () => { if (sock) sock.destroy(); srv.close(); } };
}
const { RPCS3, FONTE, QT_DIR } = process.env, SAIDA = process.env.SAIDA || path.join(require('os').tmpdir(), 'ar-ps3'), HOME = path.join(SAIDA, 'casa');
const ELF = path.join(FONTE, 'bin', 'test', process.env.ELF || 'gs_gcm_cube.elf');
const sleep = ms => new Promise(r => setTimeout(r, ms)), foto = n => {
  const arq = path.join(SAIDA, n + '.png');
  if (!WIN) return execFileSync('import', ['-window', 'root', arq]);
  try { execFileSync('powershell', ['-NoProfile', '-Command', `Add-Type -AssemblyName System.Windows.Forms,System.Drawing; $b=[System.Windows.Forms.Screen]::PrimaryScreen.Bounds; $i=New-Object System.Drawing.Bitmap $b.Width,$b.Height; [System.Drawing.Graphics]::FromImage($i).CopyFromScreen(0,0,0,0,$i.Size); $i.Save('${arq}')`], { timeout: 60000 }); } catch (e) { console.log('    sem foto', n); }
};
// Windows: as janelas que existem dentro da do app (classe, visível, lugar), para entender uma foto sem o jogo
const janelas = pai => {
  if (!WIN) return;
  try {
    console.log(execFileSync('powershell', ['-NoProfile', '-Command', `Add-Type -TypeDefinition 'using System; using System.Text; using System.Runtime.InteropServices; public class J { public delegate bool F(IntPtr h, IntPtr l); [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr p, F f, IntPtr l); [DllImport("user32.dll")] static extern int GetClassName(IntPtr h, StringBuilder s, int n); [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h); public struct R { public int a, b, c, d; } [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out R r); [DllImport("user32.dll")] static extern int GetWindowLong(IntPtr h, int i); public static void V(IntPtr p) { Console.WriteLine("    janela do app estilo estendido=" + GetWindowLong(p, -20).ToString("x")); EnumChildWindows(p, (h, l) => { var s = new StringBuilder(200); GetClassName(h, s, 200); R r; GetWindowRect(h, out r); Console.WriteLine("    janela " + h + " " + s + " visivel=" + IsWindowVisible(h) + " " + r.a + "," + r.b + "," + r.c + "," + r.d + " estilo=" + GetWindowLong(h, -16).ToString("x")); return true; }, IntPtr.Zero); } }'; [J]::V([IntPtr]${pai})`], { timeout: 60000 }).toString().trimEnd());
  } catch (e) { console.log('    sem lista de janelas'); }
};
const evs = []; let ruins = 0; const ok = (n, c, i = '') => { if (!c) ruins++; console.log((c ? 'OK    ' : 'FALHA ') + n + (i !== '' ? ' :: ' + i : '')); };
const ate = async (f, ms = 8000) => { const t = Date.now(); while (Date.now() - t < ms) { const r = await f(); if (r) return r; await sleep(150); } return null; };
if (!process.env.COM_PLACA) app.disableHardwareAcceleration(); // COM_PLACA: a janela do app composta como num PC comum
process.on('unhandledRejection', e => { console.log('FALHA', e && e.stack || e); app.exit(1); });
app.whenReady().then(async () => {
  const CFG = WIN ? path.join(path.dirname(RPCS3), 'config') : path.join(HOME, '.config', 'rpcs3'); fs.mkdirSync(CFG, { recursive: true }); fs.mkdirSync(SAIDA, { recursive: true });
  // sem o firmware da Sony: as bibliotecas do console ficam todas por conta do RPCS3 (serve para os programas de teste, não para jogos)
  const libs = [...fs.readFileSync(path.join(FONTE, 'rpcs3', 'Emu', 'Cell', 'lv2', 'sys_prx.cpp'), 'utf8').matchAll(/\{ "([\w.+-]+\.sprx)", \d+ \}/g)].map(m => m[1]);
  fs.writeFileSync(path.join(CFG, 'config.yml'), 'Core:\n' + (WIN ? '' : '  PPU Decoder: Interpreter (static)\n') + '  Libraries Control:\n' + libs.map(l => `    - ${l}:hle\n`).join('')
    + 'Video:\n  Renderer: Vulkan\n  Shader Mode: Legacy Recompiler (single-threaded)\nAudio:\n  Renderer: "Null"\n');
  // botões escolhidos no app: o emulador lê este arquivo e monta os controles dele (linhas erradas não entram)
  const BOT = path.join(CFG, 'input_configs', 'AdvanceRetro-botoes.txt'), PADS = path.join(CFG, 'input_configs', 'global', 'AdvanceRetro.yml');
  fs.mkdirSync(path.dirname(BOT), { recursive: true }); fs.writeFileSync(BOT, 'key|Cross|K\nkey|Right|Space\nkey|Circle|Comma\nkey|PS Button|P\nkey|Square|a"b\\c\r\nlixo\npad|Cross|South\n');
  const w = new BrowserWindow({ x: 0, y: 0, width: 1000, height: 640, frame: false }); await w.loadURL('data:text/html,<body style="background:%23304070;color:white;font:20px sans-serif">Barra do app</body>');
  const s = createSession({ onEvent: e => { evs.push(e); if (e.ev !== 'perf' && e.ev !== 'ack') console.log('   ', JSON.stringify(e)); }, onClose: r => console.log('    canal fechou', r) });
  const parent = w.getNativeWindowHandle().readUInt32LE(0); console.log('janela', parent, s.address);
  const args = ['--no-gui', '--ar-ipc', s.address, ...(process.env.SOLTO ? [] : ['--ar-parent', String(parent)]), '--allow-any-location', ELF];
  const p = spawn(RPCS3, args, { env: { ...process.env, AR_IPC_TOKEN: s.token, ...(WIN ? {} : { HOME, XDG_CONFIG_HOME: HOME + '/.config', XDG_CACHE_HOME: HOME + '/.cache', LD_LIBRARY_PATH: QT_DIR + '/lib', QT_PLUGIN_PATH: QT_DIR + '/plugins', QT_QPA_PLATFORM: 'xcb' }) }, stdio: ['ignore', fs.openSync(path.join(SAIDA, 'saida.txt'), 'w'), fs.openSync(path.join(SAIDA, 'erros.txt'), 'w')] });
  let saiu = null; p.on('exit', (c, g) => { saiu = [c, g].join(); console.log('    saiu', saiu); });
  const raw = l => s.raw(l), ack = async l => { const n = evs.length; raw(l); const c = l.split(' ')[0]; const r = await ate(() => evs.slice(n).find(e => (e.ev === 'ack' || e.ev === 'error') && e.cmd === c)); return r ? r.ev + (r.message ? ':' + r.message : '') : 'nada'; };
  const h = await Promise.race([s.ready.catch(e => 'erro ' + e), sleep(60000).then(() => 'tempo')]); ok('hello', h && h.emu === 'rpcs3', JSON.stringify(h));
  ok('bounds', (await ack('bounds 0 60 1000 580')) === 'ack'); ok('jogo rodando', await ate(() => evs.find(e => e.ev === 'state' && e.state === 'running'), 30000)); ok('quadros', await ate(() => evs.find(e => e.ev === 'perf' && e.fps > 5), 120000), JSON.stringify(evs.filter(e => e.ev === 'perf').slice(-1)[0])); await sleep(1500);
  foto('1-cubo'); janelas(parent);
  if (process.env.MODO) {
  const modo = process.env.MODO;
  if (modo === 'teclas') {
    // mouse e teclado do sistema, como uma pessoa
    const ps = c => execFileSync('powershell', ['-NoProfile', '-Command', c], { timeout: 60000 });
    const MOUSE = `Add-Type -Name U -Namespace M -MemberDefinition '[DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y); [DllImport("user32.dll")] public static extern void mouse_event(uint f, uint x, uint y, uint d, UIntPtr e);'; [M.U]::SetCursorPos(500,300);`;
    const CLIQUE = '[M.U]::mouse_event(2,0,0,0,[UIntPtr]::Zero); [M.U]::mouse_event(4,0,0,0,[UIntPtr]::Zero);';
    const clica = n => (WIN ? ps(MOUSE + Array(n).fill(CLIQUE).join(' Start-Sleep -Milliseconds 90; ')) : execFileSync('xdotool', ['mousemove', '500', '300', 'click', '--repeat', String(n), '--delay', '80', '1']));
    const tecla = k => {
      if (WIN) return ps(`(New-Object -ComObject WScript.Shell).SendKeys('{${k === 'Escape' ? 'ESC' : k}}')`);
      for (const j of execFileSync('xdotool', ['search', '--pid', String(p.pid)]).toString().trim().split('\n')) { try { execFileSync('xdotool', ['windowfocus', j], { stdio: 'ignore' }); } catch {} }
      execFileSync('xdotool', ['key', k]);
    };
    const yml = () => { try { return fs.readFileSync(PADS, 'utf8'); } catch { return ''; } };
    ok('botões do app nos controles', /^    Right: "Space"\r?$/m.test(yml()) && /^    Circle: "Comma"\r?$/m.test(yml()) && /^    Square: "a\\"b\\\\c"\r?$/m.test(yml()) && !/PS Button: "?P/.test(yml()), yml().replace(/\s+/g, ' '));
    clica(1); await sleep(800);
    for (const [k, f] of [['Escape', e => e.ev === 'escape'], ['F3', e => e.key === 'F3'], ['F11', e => e.key === 'F11']]) { const n = evs.length; tecla(k); ok('tecla ' + k + ' chega ao app', await ate(() => evs.slice(n).find(f), 3000)); }
    // trocados com o jogo aberto
    fs.writeFileSync(BOT, 'key|Cross|Q\n'); ok('troca os botões na hora', (await ack('pads')) === 'ack' && await ate(() => /^    Cross: "Q"\r?$/m.test(yml()) && !/Space/.test(yml()), 3000));
    const n = evs.length; clica(2); ok('clique duplo vale F11', await ate(() => evs.slice(n).find(e => e.key === 'F11'), 3000)); foto('7-teclas');
  }
  // uma janela transparente por cima do jogo, recortada em volta de um painel, como a do app (música, FPS, speedrun)
  if (modo === 'camada') {
    const cor = async n => { foto(n); await sleep(200); const { nativeImage } = require('electron'), i = nativeImage.createFromPath(path.join(SAIDA, n + '.png')), L = i.getSize().width, b = i.toBitmap(), k = (400 * L + 500) * 4; return [b[k + 2], b[k + 1], b[k]].join(); };
    const cinza = c => c.split(',').every(v => Math.abs(v - 170) < 8);
    let c = await cor('c0-antes'); ok('jogo antes da camada', cinza(c), c);
    const f = new BrowserWindow({ parent: w, x: 0, y: 60, width: 1000, height: 580, show: false, frame: false, transparent: true, backgroundColor: '#00000000', hasShadow: false, thickFrame: false, roundedCorners: false, focusable: false, skipTaskbar: true, resizable: false });
    await f.loadURL('data:text/html,<body style="margin:0;background:transparent"><div style="position:absolute;left:12px;top:12px;width:90px;height:40px;background:%23222;color:%235e8">60 FPS</div>');
    f.setShape([{ x: 12, y: 12, width: 90, height: 40 }]); f.showInactive(); await sleep(2500); c = await cor('c1-com'); ok('jogo em volta da camada', cinza(c), c); janelas(parent);
    f.setShape([]); await sleep(1500); c = await cor('c2-sem-recorte'); ok('com a camada inteira, sem recorte', cinza(c), c);
    f.hide(); await sleep(1500); c = await cor('c3-depois'); ok('jogo depois da camada', cinza(c), c);
  }
  if (modo === 'longe') {
    // quem joga de longe: a peça do jogo anda com os botões que vêm pelo canal, e o jogador 2 entra e sai
    const { nativeImage } = require('electron');
    // a peça é verde-escura: onde está o meio dela
    const peca = n => { foto(n); const i = nativeImage.createFromPath(path.join(SAIDA, n + '.png')), L = i.getSize().width, b = i.toBitmap(); let x = 0, k = 0; for (let v = 70; v < 630; v += 3) for (let u = 5; u < 995; u += 3) { const o = (v * L + u) * 4; if (b[o + 1] > 40 && b[o + 1] < 90 && b[o + 2] < 50 && b[o + 1] > b[o + 2] + 15) { x += u; k++; } } return k > 20 ? Math.round(x / k) : null; };
    const aperta = async bits => { raw(`input 1 ${bits} 128 128 128 128`); await sleep(180); raw('input 1 0 128 128 128 128'); await sleep(180); };
    const a = peca('l0'); await aperta(128); const d = peca('l1-direita'); await aperta(64); const e = peca('l2-esquerda'); raw('input 1 off'); const f = peca('l3-solto');
    ok('a peça vai para a direita e volta', a && d && e && d > a + 20 && e < d - 20, JSON.stringify([a, d, e, f]));
    raw('input 2 1 128 128 128 128'); await sleep(1500); raw('input 2 off'); await sleep(500); raw('input 3 0 0 255 128 128'); await sleep(500); raw('input 3 off');
    for (const l of ['input 5 0 128 128 128 128', 'input 1 70000 128 128 128 128', 'input 1 0 300 0 0 0', 'input 1 0']) { const r = await ack(l); ok('recusa ' + l, r.startsWith('error'), r); }
    const n = evs.length; ok('troca de controles no meio', (await ack('pads')) === 'ack' && await ate(() => evs.slice(n).find(q => q.ev === 'perf' && q.fps > 5), 9000)); foto('l3-fim');
  }
  if (modo === 'pausado') { await ack('pause'); await ack('hide'); }
  if (modo === 'queda') { s.close(); ok('app caiu: o emulador fecha sozinho', await ate(() => saiu !== null, 15000), saiu); }
  else ok('sai', (await ack('stop')) === 'ack' && await ate(() => saiu !== null, 15000), saiu);
  // o registro do RPCS3 só fica inteiro depois que ele fecha (compactado)
  if (modo === 'longe') {
    await sleep(1500); const z = require('zlib'), casa = path.dirname(RPCS3), L = path.join(HOME, '.cache', 'rpcs3');
    const lista = (WIN ? [casa, path.join(casa, 'cache'), path.join(casa, 'log')] : [L]).flatMap(D => { try { return fs.readdirSync(D).filter(f => /^RPCS3\.(log|buf)/.test(f)).map(f => path.join(D, f)); } catch { return []; } });
    const t = lista.map(f => { try { const b = fs.readFileSync(f); return (f.endsWith('.gz') ? z.gunzipSync(b, { finishFlush: z.constants.Z_SYNC_FLUSH }) : b).toString(); } catch { return ''; } }).join('\n'), l = (t.match(/Jogador \d entrou de longe/g) || []).join();
    ok('os jogadores 2 e 3 entraram no console', /Jogador 2/.test(l) && /Jogador 3/.test(l), l || JSON.stringify([lista, t.length, t.indexOf('Controles ligados'), t.replace(/\0+/g, '').slice(-600)]));
  }
  } else if (!saiu) {
    ok('pausa', (await ack('pause')) === 'ack' && await ate(() => evs.at(-1).state === 'paused' || evs.find(e => e.state === 'paused'))); ok('esconde', (await ack('hide')) === 'ack'); await sleep(500); foto('2-escondido');
    ok('volta', (await ack('show')) === 'ack' && (await ack('resume')) === 'ack'); await sleep(900); foto('3-volta');
    ok('muda de tamanho', (await ack('bounds 100 100 640 400')) === 'ack'); await sleep(1200); foto('4-tamanho');
    for (const l of ['set scale 200', 'set volume 30', 'set stretch 1', 'set upscaler 2', 'set sharpen 80', 'set speed 0', 'set speed 100', 'set show_fps 1', 'set cursor 0', 'set cursor 1', 'ping', 'pads', 'screenshot']) { const r = await ack(l); ok(l, r === 'ack', r); }
    await sleep(1500); foto('5-ajustes'); for (const l of ['set scale 900', 'set speed 50', 'set nada 1', 'xyz', 'bounds a b c d']) { const r = await ack(l); ok('recusa ' + l, r.startsWith('error'), r); }
    const n = evs.length; ok('reinicia', (await ack('reset')) === 'ack' && await ate(() => evs.slice(n).find(e => e.state === 'running'), 20000)); await sleep(2500); foto('6-reinicio'); ok('continua com quadros', await ate(() => evs.slice(-6).find(e => e.ev === 'perf' && e.fps > 5), 9000));
    ok('sai', (await ack('stop')) === 'ack' && await ate(() => saiu !== null, 15000), saiu);
  }
  if (saiu === null) { p.kill('SIGKILL'); } console.log(ruins + ' falhas'); app.exit(ruins ? 1 : 0);
});
