# Smoke de 5 minutos no console

Roteiro para rodar uma vez em cada build que vai para release, no console real. Não substitui os testes de PC (`tests/`) nem o teste de stream longo.

## Cabeçalho (obrigatório em todo relatório)

- **SHA da base:** commit do código testado (origin/master ou SHA do PR).
- **sha256 do Equinox.nro:** `sha256sum Equinox.nro` do arquivo que foi enviado ao console.
- **Onde rodou:** console (modelo e firmware) ou Eden (versão).
- **Solstice:** versão do host, ou "sem host".
- **Data e hora local.**

## Antes de começar

- PC e console na mesma rede. O IP do console aparece na tela de Gerenciar pelo navegador.
- Solstice ligado, só se o passo 3 for feito.
- Para o passo 5: um jogo retrô que você já tem no cartão. Não baixe ROM para o teste.
- Tire screenshot antes e depois de cada passo.

## Passos

| # | Ação | Esperado | Screenshot |
|---|------|----------|------------|
| 1 | Na HOME, abrir o hbmenu com memória cheia: `{hold: R}`, `{press: A}`, `{wait_ms: 3000}`, `{release: R}` | hbmenu abre sem aviso de pouca memória (modo applet) | antes e depois |
| 2 | Apertar Y no hbmenu e enviar o `Equinox.nro` pelo `launch_nro` | Equinox abre na tela inicial, sem erro nem volta à HOME | sim |
| 3 | Parear com o host: adicionar o PC e digitar o PIN | host aparece como pareado | sim |
| 4 | Ligar Configurações > Sistema > Gerenciar pelo navegador. Abrir o endereço no PC com o PIN e abrir Settings na página | a página carrega e Settings abre sem o Switch cair | sim (console e PC) |
| 5 | Abrir o jogo retrô do cartão e rodar 10 s | o jogo roda e o app não volta à HOME | sim |
| 6 | Voltar com B até a biblioteca | biblioteca abre sem travar | sim |
| 7 | Sair pela HOME | Equinox fecha e a HOME mostra o app sem "EM EXECUÇÃO" preso | sim |

Se o passo 7 deixar o tile do hub preso em "EM EXECUÇÃO", aperte B no hub e confirme por screenshot.

## Resultado

Para cada passo, anote **passou**, **falhou** ou **não executado** com o motivo. Marque "passou" só com a tela vista ou a saída do teste.

| # | Resultado | Tempo | Screenshot |
|---|-----------|-------|------------|

## Se falhar

1. Reproduza uma segunda vez antes de reportar.
2. Reporte ao Eqnx Dev com: passos, esperado × obtido, screenshot, SHA e sha256 do `.nro`, e o log do `library.log` quando houver.
3. Separe bug do Equinox de limitação do console ou do emulador.

## Limpeza

- Feche o Equinox, deixe o console na HOME e libere o controle virtual.
- Desligue Gerenciar pelo navegador se você o ligou no passo 4.
- Não apague arquivos do cartão que não sejam de teste.
