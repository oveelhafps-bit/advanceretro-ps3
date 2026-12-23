# AdvanceRetro PS3

> Versão do [RPCS3](https://github.com/RPCS3/rpcs3) para uso dentro do AdvanceRetro. **Não é o RPCS3 oficial** e não tem ligação com a equipe dele: problemas daqui não devem ser levados a eles. Não inclui jogos nem firmware da Sony.
>
> *This is an unofficial RPCS3 build with an "integrated mode" for the AdvanceRetro app. It is not affiliated with or supported by the RPCS3 team. No games or Sony firmware included.*

O PS3 próprio é o RPCS3 com o **modo integrado** do AdvanceRetro: o jogo é desenhado dentro da janela do app, e o app controla o emulador. O canal é local (named pipe no Windows) e pede uma senha de uso único.

A base é o commit do RPCS3 em `BASE`. O RPCS3 não tem versões estáveis: cada commit da linha principal é uma versão.

## Arquivos

| Arquivo | O que é |
| --- | --- |
| `BASE` | Commit do RPCS3 usado como base |
| `src/AdvanceRetro.h`, `src/AdvanceRetro.cpp` | O modo integrado: canal, comandos e janela dentro do app (a lista dos comandos está no `.h`) |
| `aplicar.py` | Copia os dois arquivos e põe os ganchos no RPCS3. Para com aviso se o RPCS3 mudou |
| `teste/janela.cjs` | O emulador compilado dentro de uma janela do Electron, no Windows e no Linux |
| `.github/workflows/windows.yml` | Compila para Windows (com os passos do próprio RPCS3) e roda o teste |

## O que o app controla com o jogo aberto

Pausar, continuar, reiniciar, sair, captura, posição e tamanho, resolução (25% a 800%), volume, sincronia vertical, esticar a imagem, filtro (vizinho mais próximo, bilinear, FSR) e nitidez, FPS na tela, tirar o limite de quadros e a seta do mouse. Enquanto o RPCS3 prepara o jogo (na primeira vez pode levar minutos), ele manda o andamento ao app (`progress`).

A velocidade é só normal ou sem limite, e os estados salvos ficaram para depois (no RPCS3 eles são experimentais e fecham o jogo para gravar).

## Firmware

Jogos precisam do firmware oficial do PS3, da Sony. Ele nunca vai junto: a pessoa baixa no site da PlayStation e o RPCS3 instala. Não existe substituto livre. Só os programas de teste rodam sem ele.

## Testado (23/12/2026, Linux, sem placa de vídeo, sem LLVM)

Com `gs_gcm_cube.elf` e `gs_gcm_tetris.elf`, que vêm no código do RPCS3: conectar, desenhar dentro da janela do app, pausar, esconder e voltar, mudar de tamanho, todos os ajustes acima, recusar comando errado, reiniciar, Esc, F3, F11 e clique duplo, sair (também pausado) e fechar sozinho quando o app cai.

Falta: Windows, controles, jogo comercial com firmware, som e placa de vídeo.

## Compilar

```sh
git clone https://github.com/RPCS3/rpcs3 && cd rpcs3 && git checkout $(cat ../BASE)
python3 ../aplicar.py .
```

Depois, siga o [BUILDING.md](https://github.com/RPCS3/rpcs3/blob/master/BUILDING.md) do RPCS3. No GitHub, a compilação para Windows roda sozinha a cada mudança e o resultado fica em "Artifacts".

## Licença

O RPCS3 é GPL-2.0 (`LICENSE`), e as nossas mudanças são GPL-2.0 ou posterior. Quem receber o emulador tem direito ao código. Este código foi escrito com ajuda de IA e nada daqui é enviado ao RPCS3, que pede a declaração do uso de IA e uma pessoa que responda pelo código.
