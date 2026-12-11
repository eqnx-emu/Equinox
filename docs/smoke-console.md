# Smoke de 5 minutos no console

Roteiro para rodar uma vez em cada build que vai para release, no console real. Não substitui os testes de PC (`tests/`) nem o teste de stream longo.

## Cabeçalho (obrigatório em todo relatório)

- **SHA da base:** commit do código testado (origin/master ou SHA do PR).
- **sha256 do Equinox.nro:** `sha256sum Equinox.nro` do arquivo que foi enviado ao console.
- **Onde rodou:** console (modelo, firmware e versão do Atmosphere) ou Eden (versão).
- **Solstice:** versão do host, ou "sem host".
- **Data e hora local.**

## Antes de começar

- PC e console na mesma rede. O IP do console aparece na tela de Gerenciar pelo navegador.
- O console está na HOME do switch-home (launcher do time). Ele não tem NetLoader: o `.nro` entra por FTP.
- **Instalação do build:** antes de sobrescrever, copie o `/switch/Equinox/Equinox.nro` atual para uma pasta de backup no PC e confirme o tamanho. Depois envie o build de teste para `/switch/Equinox/Equinox.nro` e confirme o tamanho enviado.
- Solstice ligado, só se o passo 3 for feito. O PIN do pareamento é digitado na UI admin do Solstice (`https://<host>:47990`), o que exige um login de quem administra o host.
- Para o passo 5: um jogo retrô que você já tem no cartão. Não baixe ROM para o teste.
- Tire screenshot antes e depois de cada passo.

## Passos

| # | Ação | Esperado | Screenshot |
|---|------|----------|------------|
| 1 | Na HOME (switch-home), aba **Homebrews**, abrir o tile **Equinox** (instalado conforme "Antes de começar") | Equinox abre a tela inicial. Em **Sobre**, a versão é a do build testado | antes e depois |
| 2 | Conferir a tela inicial do Equinox | sem erro e sem voltar à HOME | sim |
| 3 | Parear com o host: no Solstice, digitar na UI admin o PIN mostrado no console | host aparece como pareado (`PairStatus 1` no `/serverinfo`). Se não houver login no host, marcar **bloqueado** e seguir | sim |
| 4 | Ligar Configurações > Sistema > Gerenciar pelo navegador. Abrir o endereço no PC com o PIN e abrir Settings na página | a página carrega e Settings abre sem o Switch cair | sim (console e PC) |
| 5 | Abrir o jogo retrô do cartão e rodar 10 s | o jogo roda e o app não volta à HOME | sim |
| 6 | Sair do jogo com **HOME** (não com B). Dentro do jogo, B fica no jogo e não volta à biblioteca | HOME leva ao switch-home com o Equinox ainda aberto no hub ("A VOLTA PARA O JOGO") | sim |
| 7 | No tile **Equinox** do hub, apertar Y > "Fechar", confirmar "Fechar Equinox?" | aparece "Software fechado" e o tile deixa de mostrar ABERTO | sim |

## Conhecido (não é falha do Equinox)

- **Banner "EM EXECUÇÃO" no hub:** pode continuar no cabeçalho do switch-home depois de fechar o Equinox. Ele some quando o foco muda de tile (por exemplo, DLEFT e DRIGHT). Isso é do switch-home. Anote no relatório, sem marcar falha. Apertar B no hub não limpa o banner.
- **Versão no tile:** o hub pode mostrar a versão antiga (cache do launcher). A versão real é a de **Sobre** dentro do app.
- **B dentro do jogo** não volta à biblioteca do Equinox. Use HOME (passo 6).

## Resultado

Para cada passo, anote **passou**, **falhou**, **bloqueado** ou **não executado** com o motivo. Marque "passou" só com a tela vista ou a saída do teste.

| # | Resultado | Tempo | Screenshot |
|---|-----------|-------|------------|

## Se falhar

1. Reproduza uma segunda vez antes de reportar.
2. Reporte ao Eqnx Dev com: passos, esperado × obtido, screenshot, SHA e sha256 do `.nro`, e o log do `library.log` quando houver.
3. Separe bug do Equinox de limitação do console ou do emulador.

## Limpeza

- Feche o Equinox, deixe o console na HOME do switch-home e libere o controle virtual.
- Desligue Gerenciar pelo navegador se você o ligou no passo 4.
- Não apague arquivos do cartão que não sejam de teste.
