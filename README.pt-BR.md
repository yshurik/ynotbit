# ynotbit — why not bit?

[English](README.md) | [Deutsch](README.de.md) | [Español](README.es.md) | [Français](README.fr.md) | **Português (Brasil)** | [日本語](README.ja.md) | [한국어](README.ko.md) | [简体中文](README.zh-CN.md) | [繁體中文](README.zh-TW.md) | [Русский](README.ru.md) | [Українська](README.uk.md)

Um cliente Bitmessage compacto para desktop, baseado no [notbit](https://github.com/bpeel/notbit),
por [yshurik](https://github.com/yshurik). **Versão atual: 0.9.0.**

O ynotbit guarda as chaves das identidades em um cofre protegido por senha e a correspondência em
um documento de caixa de correio separado e criptografado. O seu retransmissor sem chaves continua
coletando objetos da rede enquanto o cofre está bloqueado. Ao desbloquear, ele examina os objetos
retidos e salva na caixa de correio as cartas que são para você.

![O ynotbit lendo uma carta em Markdown de um contato com nome](docs/images/pt_BR/desktop.png)

| Chats | Assinaturas | Imagens em uma carta | Resposta |
|---|---|---|---|
| ![Um chat: mensagens em Markdown com marcas de entrega, ao lado da lista de chats](docs/images/pt_BR/chats.png) | ![O Feed: as publicações de todos os remetentes seguidos em um só fluxo, abaixo de uma caixa para escrever uma publicação](docs/images/pt_BR/subscriptions.png) | ![Uma carta com uma imagem](docs/images/pt_BR/pictures.png) | ![Uma resposta que cita a carta no mesmo editor](docs/images/pt_BR/reply.png) |

| Canais | Contatos | Escrever para um contato |
|---|---|---|
| ![Um canal com publicações dos membros](docs/images/pt_BR/channels.png) | ![O catálogo de endereços](docs/images/pt_BR/contacts.png) | ![O editor de cartas com o nome do destinatário](docs/images/pt_BR/composer.png) |

## Download

[**Versão v0.9.0**](https://github.com/yshurik/ynotbit/releases/tag/v0.9.0): downloads prontos,
testados na CI, para Linux (x86_64), macOS (Apple Silicon) e Windows (x86_64). Veja em
[Limitações atuais](#limitações-atuais), mais abaixo, o que cada build garante e o que não garante.

**macOS:** o app tem só uma assinatura ad hoc e não é notarizado, então o macOS mantém a cópia
baixada em quarentena. Depois de mover o `ynotbit.app` para `/Applications`, remova a quarentena uma
vez:

```sh
sudo xattr -cr /Applications/ynotbit.app
```

Se o idioma do sistema for português, a interface aparece em português do Brasil. Você também pode
escolher o idioma em **Configurações → Aparência** (vale depois de reiniciar).

## Como usar o app

1. Crie ou abra um arquivo `.bmvault`. **Arquivo → Novo cofre…** (ou **Criar cofre** na tela de
   bloqueio) abre uma única caixa de diálogo que cria o cofre e a primeira identidade dele, com
   chaves aleatórias ou a partir de uma frase secreta, com uma busca opcional por um endereço mais
   curto. **Identidade → Criar identidade…** usa a mesma caixa de diálogo; você também pode importar
   o `keys.dat` ou entrar em um canal com a frase compartilhada e o endereço esperado.
2. Crie ou abra um documento `.bmmail` em Documentos ou em outra pasta onde se possa gravar.
3. Escolha **Escrever uma carta**, selecione o remetente e escolha um destinatário: digite o nome de
   um contato ou um endereço BM, ou use o botão de contatos ao lado de **Para**.
   As alterações são salvas automaticamente na caixa de correio criptografada.
4. Escolha **Enviar**. Os rascunhos existentes têm um controle **Editar / Enviar**.
5. Acompanhe o andamento na **Caixa de saída**. A busca de chaves e a prova de trabalho podem
   demorar; a confirmação do destinatário é assíncrona e não é uma confirmação de leitura.
6. Bloqueie o cofre quando terminar. A preparação pausa, a caixa de correio fecha e o
   retransmissor continua tratando os objetos de rede criptografados já entregues.

Quem escreve para você, com uma carta para uma das suas identidades ou com um chat, entra sozinho
no catálogo de endereços quando a mensagem chega, cada um com um nome tirado do endereço (um nome
como Noble Llama of Discourse, que você pode mudar em **Contatos**). Uma transmissão ou uma
publicação de canal não adiciona ninguém. Se você tirar alguém do catálogo, a pessoa fica de fora,
por mais que escreva; se você adicionar de novo à mão, ela volta a ser adicionada sozinha. Para dar
nome a qualquer outra pessoa, clique no botão de pessoa com um mais ao lado do endereço dela em uma
carta ou no alto de um chat, ou use **Contatos → Adicionar contato…**. Os nomes aparecem então na
lista de mensagens, no leitor e no editor de cartas, sempre ao lado do endereço completo.

Para conversar, abra **Chats** na barra lateral e escolha **Novo chat**: digite o nome de um
contato ou um endereço BM e, se tiver várias identidades, escolha com qual conversar. As mensagens
são em Markdown; Enter envia e Shift+Enter começa uma nova linha. Um chat mantém a identidade
dele, então a mesma pessoa com duas das suas identidades são dois chats. A marca embaixo da sua
mensagem mostra até onde ela chegou: aguardando, enviada para a rede, entregue (a confirmação do
destinatário, não uma confirmação de leitura). Uma mensagem de chat vive 24 horas na rede, e a que
não foi entregue até lá aparece como expirada; os chats ficam na sua caixa de correio e nos backups
dela, fora da Caixa de entrada.

Para seguir as transmissões de um remetente, abra **Assinaturas** e escolha **+ Assinar…** (ou
**Identidade → Assinar transmissões…**) e informe o endereço BM dele ou um apelido como `@ben`, que
um nickbot consulta para você (a resposta leva alguns minutos); as publicações aparecem como feed.
Caixas de correio novas já seguem o Resumo do Bitmessage e os avisos de atualização do ynotbit. A
página abre no **Feed**: as publicações de todos os remetentes seguidos em uma só lista, as mais
novas primeiro, cada uma com o remetente no alto e, ao lado do endereço, botões para copiá-lo,
escrever uma carta para o remetente e perguntar o apelido dele a um nickbot; escolha um remetente
para ver só as dele (os mesmos botões estão no cabeçalho) e clique com o botão direito em um
remetente (ou no Feed) para **Marcar tudo como lido**. Uma publicação longa mostra as primeiras
linhas, tantas quanto a altura da coluna de botões ao lado, com **Mostrar mais** embaixo;
**Mostrar menos** a fecha de novo.

A estrela no fim da primeira linha de uma publicação guarda a publicação. **Com estrela**, o item
embaixo do Feed, lista as publicações guardadas, a última marcada primeiro, cada uma com o
remetente no alto; tire a estrela e a publicação sai dali. Uma publicação arquivada continua em
**Com estrela** (o botão Arquivar dela fica desativado), e a que vai para a lixeira não aparece ali.

No alto do **Feed** há uma caixa para escrever uma publicação sua: clique em “No que você está
pensando?” e ela abre com a identidade de onde publicar (não um canal: um canal não tem seguidores;
escreva nele pela página dele), o editor Markdown do editor de cartas com os botões de negrito,
itálico, código, link e imagem, e **Publicar** (Ctrl+Enter, Cmd+Enter no Mac). A primeira linha do
texto é o assunto da publicação. O que você digita é guardado como rascunho da caixa de correio um
instante depois que você para, para que sair da página ou fechar o app não o perca, e a caixa o
traz de volta da próxima vez; esvaziar a caixa manda o rascunho para a Lixeira. **Abrir no editor
de cartas** leva o texto para lá, como o mesmo rascunho. A partir da metade do espaço que uma carta
tem, a caixa mostra quanto o texto ocupa; acima do limite o medidor fica vermelho e Publicar fica
desativado. Depois de Publicar, uma linha embaixo da caixa acompanha a publicação: preparando a
prova de trabalho, enviando, enviada, ou por que ela não saiu. A primeira publicação de uma
identidade passa a seguir essa identidade, para que a publicação volte da rede para o Feed, já
lida.

O ynotbit também escuta, em silêncio, as transmissões de todos com quem você se relaciona: seus
contatos, e quem recebe suas cartas, conversa com você ou escreve para você (menos os canais). Um
remetente assim só aparece em **Assinaturas** depois de publicar algo, ou se você assinar de
propósito; a lista põe no alto o remetente que publicou por último. Uma caixa de correio de antes é
atualizada uma vez, assim como tudo o que uma importação do PyBitmessage traz.

Para adicionar uma imagem a uma carta, use o botão **+** do editor de cartas, o menu de contexto ou
solte arquivos de imagem sobre a carta. Arquivos de qualquer outro tipo são anexados do mesmo jeito
(**Anexar arquivos...** no menu **+**, o clipe da caixa de publicação do Feed, ou soltando em
qualquer lugar do editor) e aparecem como uma ficha com o nome e o tamanho. Clique em um arquivo de
uma carta para salvá-lo, ou arraste-o para uma pasta; um arquivo salvo leva a marca de download do
sistema, então o sistema pergunta antes de executar um programa que alguém enviou.

Fechar a janela não encerra o ynotbit. Ele continua na área de notificação (a barra de menus no
macOS), recebendo, e o menu do ícone tem **Mostrar o ynotbit** ou **Ocultar o ynotbit**, **Nova
carta**, **Novo chat**, **Configurações…** e **Sair**. Escolha **Sair** para encerrar o app (no
Windows e no Linux, também está em **Arquivo**). Onde um desktop não tem área de notificação (GNOME
sem a extensão), fechar a janela encerra o app, como antes. Abrir o ynotbit de novo mostra a janela
do que já está rodando.

**Arquivo → Fazer backup da caixa de correio e do cofre** salva os dois documentos. Guarde os dois:
uma caixa de correio sozinha não consegue recuperar a chave de criptografia dela. Trocar uma senha
não invalida cópias antigas do cofre nem backups. A importação preserva o `keys.dat` original, em
texto puro.

**Arquivo → Importar dados do PyBitmessage…** traz as identidades, canais, catálogo de endereços,
assinaturas e cartas de uma instalação do PyBitmessage para o cofre e a caixa de correio abertos.
A importação procura na pasta habitual do PyBitmessage (`~/Library/Application Support/PyBitmessage`
no macOS, `%APPDATA%\PyBitmessage` no Windows, `~/.config/PyBitmessage` no Linux), ou você escolhe
a pasta; ela mostra o que a pasta contém e importa com uma barra de progresso e o tempo restante.
As cartas mantêm as datas e se foram lidas; as cartas que o PyBitmessage ainda não tinha enviado
viram rascunhos, e nada é enviado. Os arquivos do PyBitmessage são só lidos, então ele pode
continuar rodando, e importar de novo só adiciona o que falta. Dados de rede, chaves públicas
salvas, a lista negra e a lista branca não são importados.
As pessoas que escreveram as cartas importadas, e aquelas para quem as enviadas foram, entram no
catálogo de endereços, cada uma com um nome tirado do endereço.
Se houver dados do PyBitmessage no computador, a importação é oferecida a uma caixa de correio que
ainda não passou por ela toda vez que a caixa é aberta ou criada, até a importação ser feita ou
você escolher Não perguntar novamente. Ao fim da importação, o ynotbit lembra que o PyBitmessage
guarda os dados dele, incluindo as suas chaves privadas, sem criptografia, para que, depois de
migrar totalmente, você considere excluir a pasta dele; o ynotbit nunca a exclui.

**Apelidos.** Um *nickbot* é um serviço que dá nomes curtos a endereços do Bitmessage: `@ben` para
uma pessoa, `/echobot` para um bot, `#general` para um canal. **Configurações → Nickbots** lista até
cinco (o primeiro é o padrão; cada um tem uma cor, tirada dos níveis de citação de uma carta, e um
apelido aparece na cor do nickbot que o garante). **Contatos → Encontrar pessoas…** pergunta a um
nickbot por um apelido, um nome ou um endereço e adiciona o que encontrar ao catálogo de endereços,
**+ Assinar…** aceita um apelido com `@` no lugar de um endereço, e a caixa de diálogo de nova
identidade registra o apelido da nova identidade no nickbot padrão, a menos que você desative isso.
O botão **?** ao lado do endereço de um contato sem apelido, em uma carta ou no alto de um chat,
pergunta o apelido ao nickbot padrão. As consultas saem de um canal que todo ynotbit tem, então o
nickbot não consegue saber quem pergunta; elas levam alguns minutos. O serviço em si é `nickbot/`
(Go): veja [docs/nickbot.md](docs/nickbot.md).

**Programas e assistentes de IA.** **Configurações → API e IA** deixa programas deste computador
usarem o ynotbit: uma API REST com chaves que só fazem o que você permite (somente leitura, acesso
total ou qualquer um de oito escopos, como enviar cartas, publicar ou gerenciar contatos), um fluxo
de eventos por WebSocket ou Server-Sent Events que avisa de novas cartas, chats e mudanças de
entrega assim que acontecem, e um servidor MCP para que assistentes de IA como o Claude possam ler
e, se você permitir, escrever. Com **Perguntar** ativado, nada do que um assistente escreve é
enviado antes de você clicar em Permitir. **Abrir o explorador da API** mostra a documentação da
API REST no seu navegador, onde cada solicitação pode ser testada (Swagger UI, embutido no app).
Ela escuta só em 127.0.0.1 e fica desativada até você ativar: veja
[docs/local-api.md](docs/local-api.md).

## Recursos

- Cofre portátil: Argon2id (64 MiB, 3 passadas) e XChaCha20-Poly1305; áreas de memória protegidas
  para as chaves; troca de senha; rótulos de identidade; canais determinísticos v3/v4. Uma só caixa
  de diálogo cria um cofre com a primeira identidade: chaves aleatórias, ou chaves derivadas de uma
  frase secreta do mesmo jeito que o PyBitmessage deriva, com uma busca opcional por um endereço
  mais curto.
- Caixa de correio SQLCipher: rascunhos, corpos de mensagens, endereços, chaves públicas, registros
  de entrega, tokens de confirmação, assinaturas e pontos de controle continuam criptografados.
  Caixas de correio v1 existentes migram em uma transação, sem perder rascunhos.
- Envio com as chaves públicas dos destinatários; busca de chaves públicas v2/v3/v4 e respostas;
  prova de trabalho em segundo plano e cancelável, em todos os núcleos da CPU menos um e na GPU
  (Metal no macOS, OpenCL nos outros); caixa de saída e histórico de entrega persistentes.
- Descriptografia de mensagens diretas e verificação do remetente; confirmações; novas tentativas
  automáticas limitadas ao expirar; nova tentativa e cancelamento manuais; resposta com a chave
  autenticada do remetente. Cancelar não consegue recolher objetos já retransmitidos.
- Catálogo de endereços: contatos com nomes locais e privados, guardados na caixa de correio
  criptografada e nunca enviados. Quem escreve para você é adicionado quando a mensagem chega, e um
  clique adiciona qualquer pessoa a partir de uma carta ou de um chat; nomes na lista, no leitor e
  no editor de cartas (preenchimento pelo nome e um seletor de contatos); o endereço completo fica
  sempre visível ao lado do nome.
- Os canais se chamam `#<nome>`. O nome de um canal público é a frase compartilhada dele
  (`bitmessage` é `#bitmessage`); um canal secreto tem um nome seu e uma frase digitada oculta.
  Nomes antigos `[chan] <frase>` viram `#<frase>` quando o cofre é aberto.
  Os canais têm um seletor com nome, listas de mensagens e busca próprias, e a ação Escrever no
  canal. Uma publicação em um canal é uma carta para o canal, do jeito que o PyBitmessage envia:
  **Anônimo** (assinada pelo próprio canal, o padrão) ou **Pessoal** (assinada por uma das suas
  identidades). A lista de canais se recolhe em uma coluna de identicons com pontos de não lidas.
  Os endereços BM usam uma fonte de largura fixa; cada endereço tem um identicon no estilo do GitHub.
- O leitor emoldura cada carta conforme o tipo (pessoal, pessoal em canal, publicação anônima de
  canal, transmissão) e oferece as visualizações simples, texto, Markdown e hexadecimal, detectando
  sozinho o Markdown e dados binários ilegíveis. O assunto, os detalhes e o corpo rolam juntos.
- Os detalhes da mensagem alinham os endereços do remetente e do destinatário, colorem uma
  confirmação bem-sucedida e mostram a linha do tempo de entrega registrada: preparada, chave
  disponível, enviada aos pares, confirmada ou recebida na caixa de correio.
- Publicação de transmissões (objetos v4/v5) e **Assinaturas**: os remetentes seguidos em uma barra
  como a lista de canais, e as publicações de cada remetente como um feed de cartões com Copiar
  texto, Abrir em uma janela, Arquivar e Mover para a Lixeira, uma estrela para guardar uma
  publicação (as guardadas ficam em **Com estrela**) e um botão ao lado do endereço do remetente
  para escrever uma carta para ele; uma caixa no alto do Feed escreve uma publicação sua. Caixas de
  correio novas seguem o Resumo do Bitmessage. Canais compartilhados, busca nas pastas em segundo
  plano, estado de leitura, arquivo, lixeira com restauração e exclusão definitiva explícita.
- **Chats**: conversas a dois em uma página da janela principal. A lista mostra a imagem e o nome
  de cada interlocutor, a mensagem mais recente e o horário dela, uma marca de entrega para as suas e
  o número de não lidas, com o total como selo no ícone de Chats; a conversa mostra mensagens em
  Markdown em balões com horário e marca. Um chat é entre uma das suas identidades e um
  interlocutor, e mantém essa identidade. Enter envia, Shift+Enter começa uma linha; os links
  perguntam antes e só abrem `https`. Uma mensagem de chat é uma mensagem comum do Bitmessage com o
  assunto vazio e um pequeno corpo JSON, que a rede guarda por 24 horas; ela usa a prova de
  trabalho, a publicação e a confirmação de uma carta, fica fora da Caixa de entrada e continua na
  sua caixa de correio e nos backups dela depois que a rede a descarta.
- **Contadores de não lidas**: os ícones Caixa de entrada, Canais, Assinaturas e Chats da coluna da
  esquerda têm selos com o número de não lidas, e o total aparece no ícone do app no Dock, na barra
  de tarefas ou no lançador, onde o sistema mostrar um (**Configurações → Notificações → Ícone do
  app** desativa).
- Avisos de atualização: transmissões assinadas do endereço de versões do ynotbit
  (`BM-2666hf5eAbjCJMaPwC7eG3Um55QJGM`) mostram um aviso quando sai uma versão mais nova, sem
  precisar assinar; **Configurações → Notificações** os desativa.
- Sons: **Configurações → Notificações** toca um som para um novo chat ou um novo e-mail, a partir
  de um tema de arquivos WAV. O tema embutido é retrô, e os dois sons dele são sintetizados por
  `scripts/make-default-theme.py`; um tema é um ZIP com `new-chat.wav` e `new-mail.wav`, que a mesma
  página adiciona.
- Um retransmissor notbit separado, no Linux, no macOS e no Windows, não recebe nenhuma chave do
  cofre nem da caixa de correio. Ele se identifica para os pares como `/ynotbit:<version>/`. A fila
  local limitada dele aceita objetos da rede, valida a prova de trabalho e registra a aceitação, a
  rejeição e as ofertas aos pares conectados. O estado de recebimento sobrevive a reinícios.
  Com os pares que oferecem (PyBitmessage, MiNode), a conexão passa para TLS depois do handshake,
  como faz o PyBitmessage: ECDH anônimo, que esconde o tráfego de um observador passivo, mas não
  autentica o par.
- Os objetos da rede ficam em um único arquivo SQLite, `objects.sqlite`, que o retransmissor grava
  e poda conforme os limites de retenção e que o app lê, então objetos novos chegam à caixa de
  correio na próxima atualização.
- O desktop usa Qt Widgets, sem QML nem Qt Quick. Uma lista desenhada guarda no máximo três páginas
  de 100 resumos de mensagens e só carrega o corpo da selecionada.
- O editor de cartas é um editor Markdown visual. A marca ao lado de cada parágrafo (¶, H1–H6,
  lista, código) abre **Transformar em**, como no MarkText. As respostas citam a carta no estilo do
  e-mail com `>` no mesmo editor: o texto citado pode ser editado, mas continua citado, e o leitor
  mostra os níveis de citação como barras coloridas. As cartas podem ser encaminhadas.
- As imagens viajam dentro da carta como URLs `data:` padrão do Markdown, reduzidas para caber em
  uma carta, já que o Bitmessage não tem anexos. O leitor as mostra, e também as imagens embutidas
  do PyBitmessage; só PNG, JPEG, GIF e WebP são carregados. Outros arquivos viajam inteiros do mesmo
  jeito, como um link de referência cuja URL `data:` dá nome ao arquivo (`[report.pdf][file1]` e
  `[file1]: data:application/pdf;name=report.pdf;base64,...`), então uma carta comporta cerca de
  190 KB de arquivo. Uma resposta cita os arquivos da carta que responde; um encaminhamento os leva
  adiante.
  As mensagens são exibidas com um documento Markdown seguro que não carrega arquivos locais nem
  imagens remotas. A aparência segue por padrão o esquema de cores do sistema e pode ser fixada em
  claro ou escuro.
- Interface em inglês, alemão, espanhol, francês, português do Brasil, chinês simplificado e
  tradicional, japonês, coreano, russo e ucraniano. Ela segue o idioma do sistema, ou escolha um em
  **Configurações → Aparência** (vale depois de reiniciar). As datas seguem o idioma escolhido.
- Número de pares, modo offline, reinício do nó e uma página de **Configurações** na janela
  principal (a engrenagem da barra lateral, ou **Arquivo → Configurações…**) com as seções Rede (par
  adicional, proxy SOCKS5, conexões de entrada, porta do roteador), Armazenamento, Envio, Aparência,
  Notificações, Nickbots, API e IA e Segurança; retenção configurável do cache de rede, documentos
  recentes e backup conjunto.

A entrega distingue **na fila → pedindo a chave → preparando a confirmação → prova de trabalho →
aguardando os pares → aguardando confirmação → confirmada**. Transmissões e mensagens de canal podem
terminar como **publicada**, sem confirmação de um destinatário.
Uma oferta aos pares não prova que cada par ou o destinatário final a recebeu.

## Compilação e testes

Requisitos: CMake 3.22+, C++20, Qt 6.8+ (Core, Gui, Widgets, Network, Multimedia, Test), OpenSSL,
libsodium, SQLCipher, pkg-config, Ninja.
O Python 3 roda os testes do retransmissor em loopback. Autoconf, Automake, make e Tcl são
necessários para compilar a partir do código-fonte as dependências de armazenamento fixadas.

```sh
scripts/build-dependencies.sh /absolute/scratch /absolute/deps
export PKG_CONFIG_PATH=/absolute/deps/lib/pkgconfig
cmake -S . -B build -G Ninja \
  -DCMAKE_PREFIX_PATH=/absolute/Qt/6.8.3/macos \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

No Linux, use o diretório `gcc_64` da sua instalação do Qt. O alvo do executável é `ynotbit`; o
macOS gera `ynotbit.app`. Os testes usam documentos temporários e pares em loopback, nunca mensagens
da rede pública. Os fixtures de protocolo independentes podem ser gerados de novo com
`tests/generate_wire_fixtures.py` usando Python cryptography 50.0.1; a suíte de testes normal não
precisa desse pacote.

No Windows, compile com MSVC e Ninja; obtenha OpenSSL, libsodium e SQLCipher pelo
[vcpkg](https://github.com/microsoft/vcpkg) (manifesto `vcpkg.json`, triplet `x64-windows`) em vez
de `build-dependencies.sh`, e passe
`-DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake`. A sequência exata, verificada
na CI nas três plataformas, está em `.github/workflows/release.yml`.

As traduções ficam em `translations/ynotbit_<lang>.ts` e podem ser editadas com o Qt Linguist ou
com qualquer editor de texto. Depois de mudar textos visíveis no código, rode
`cmake --build build --target update_translations` para atualizar os arquivos;
`scripts/check-translations.py` (também um teste) falha com entradas sem tradução ou marcadores
`%1` quebrados. As mensagens de erro das camadas de armazenamento e de protocolo são reunidas por
`scripts/update-error-catalog.py`.

As capturas de tela do README vêm de dados de demonstração, não de uma caixa de correio real. Gere
de novo com `cmake --build build --target readme_screenshots` e
`QT_QPA_PLATFORM=offscreen build/readme_screenshots docs/images`; as em português, com cartas de
demonstração em português, com `... docs/images/pt_BR pt_BR`.

Para empacotar um build para distribuição, com as bibliotecas de execução do Qt incluídas:

```sh
# macOS
scripts/package-macos.sh /absolute/build /absolute/ynotbit-macos-arm64.zip /absolute/Qt/6.8.3/macos
# Linux — um único AppImage autossuficiente, feito com o linuxdeploy
scripts/package-linux.sh /absolute/build /absolute/ynotbit-x86_64.AppImage /absolute/Qt/6.8.3/gcc_64
```
```powershell
# Windows
scripts/package-windows.ps1 -BuildDir C:\absolute\build -OutputZip C:\absolute\ynotbit-windows-x86_64.zip `
  -QtBinDir C:\absolute\Qt\6.8.3\msvc2022_64\bin -VcpkgBinDir C:\absolute\build\vcpkg_installed\x64-windows\bin
```

## Documentos, dados de rede e portabilidade

Os documentos do cofre e da caixa de correio ficam onde você escolher. O diretório do nó e do cache
é `ynotbit` no local de dados de aplicativo do Qt (`~/.local/share/ynotbit` no Linux). As versões
anteriores à 0.7.2 o guardavam como `NotbitDesktop/Notbit Desktop`; a primeira execução de uma
versão mais nova move essa pasta, e as configurações, para os nomes novos.
`--data-dir /absolute/path` substitui a pasta do nó. `--portable` usa `./notbit-data/node`
relativo ao diretório de onde o app é iniciado. `--offline` inicia sem conexões de rede. O
retransmissor para quando o aplicativo fecha. O retransmissor aceita conexões de entrada na porta
8444 (nunca quando há um proxy) e pede ao roteador que abra essa porta por UPnP;
**Configurações → Rede** desativa qualquer um dos dois.

A retenção de rede padrão é de 2 GiB / 90 dias, mantida pelo retransmissor em `objects.sqlite` na
pasta do nó; altere em **Configurações → Armazenamento**.
A retenção local pode durar mais que a expiração do protocolo, o que permite examinar objetos mais
tarde, ao desbloquear. Descartar um objeto retido pode impedir a recuperação depois; as cartas já
salvas na caixa de correio não são afetadas. A prova de trabalho roda em todos os núcleos da CPU
menos um, e na GPU quando há uma; `YNOTBIT_NO_GPU=1` a deixa para a CPU.

## Limitações atuais

Este ainda é um software em desenvolvimento. Os testes locais cobrem a migração de documentos,
objetos malformados, fixtures de protocolo, prova de trabalho real, a entrega pelo controlador,
bloqueio e reabertura, ações do desktop e publicação real por um retransmissor em loopback. Isto não
é uma auditoria de segurança independente nem uma certificação de interoperabilidade com a rede
pública. Bloquear libera as chaves protegidas e fecha o acesso; não há garantia de que cópias do
texto exibido feitas pelo Qt ou pelo sistema sejam apagadas de toda a memória, do swap, de despejos
de falha ou de capturas de tela.

O build empacotado para macOS é para **Apple Silicon, macOS 15.6+** e inclui as dependências de
execução. Ele tem uma assinatura ad hoc, sem assinatura Developer ID nem notarização.
Desde a 0.5.0, o build para Windows também roda o motor notbit, por meio de uma pequena camada
Winsock (`third_party/notbit/src/ntb-win32.c`). O Windows não tem um sinal que o app possa enviar
ao nó para que ele pare de forma limpa, então o nó é encerrado na saída; o trabalho que o
armazenamento tinha na fila, mas ainda não tinha gravado, se perde.
O download para Linux é um único AppImage. O paralelismo de CPU configurável não está implementado.

`.github/workflows/release.yml` compila, testa e empacota Linux, macOS e Windows a cada push de uma
tag `v*` (ou execução manual) e depois anexa os três arquivos a uma release do GitHub.

Veja a [verificação](docs/verification.md), a [arquitetura](docs/design.md) e a
[atribuição de terceiros](THIRD_PARTY.md). O código próprio do ynotbit tem licença MIT; os
componentes incluídos mantêm as próprias licenças.
