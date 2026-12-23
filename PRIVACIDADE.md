# Privacidade

O Colaê foi feito para o seu conteúdo **não passar por ninguém além de quem
está na sala**. Este texto explica, sem juridiquês, o que fica com quem.

## O que vai direto entre vocês (nunca passa pelo servidor)

- **A tela e o som transmitidos.** Vão de um computador para o outro,
  criptografados.
- **A voz.** Também vai direto entre as pessoas da sala, criptografada. Quando
  duas pessoas não conseguem se ligar direto, a voz de uma pode chegar à outra
  pela **ponte** de um terceiro da sala: o programa dele repassa a voz que ele
  já estava ouvindo, pelo canal criptografado que já existe entre eles. Não
  passa por servidor nenhum.

## O que passa pelo servidor, mas criptografado (ele não consegue ler)

O código da sala tem uma parte secreta (depois do traço) que **nunca é enviada
ao servidor**. A chave que tranca os dados sai dessa parte. Por isso o servidor
guarda, sem conseguir ler:

- os nomes das pessoas e o nome da sala;
- as mensagens do chat;
- as fotos de perfil e as prévias pequenas das transmissões;
- a descrição do que cada um compartilha.

No link de convite, o código vai depois do `#` — essa parte fica só no
navegador e também não chega ao servidor.

## O que o servidor vê

Para conseguir apresentar as pessoas umas às outras, o servidor precisa ver:

- o código curto da sala (a parte antes do traço);
- quantas pessoas estão na sala e quem está transmitindo ou na voz (sem saber
  os nomes);
- os **endereços de internet (IP e porta)** de cada um, para que os
  computadores consigam se conectar direto.

## Atualizações

Para avisar quando sai uma versão nova, o Colaê pergunta ao servidor
configurado qual é a última versão (ao abrir e a cada 6 horas). Nessa
pergunta o servidor vê só o seu IP — como já vê ao entrar numa sala — e
nada sobre o que você faz no programa. Dá para desligar em Configurações →
Geral → "Procurar atualizações sozinho".

Ao atualizar, o instalador é baixado do GitHub (onde ficam as versões do
projeto). Antes de instalar, o Colaê confere a **assinatura digital do autor**:
se o arquivo tiver sido alterado por qualquer pessoa, ele não é instalado.

## Quanto tempo fica guardado

Nada vai para banco de dados nem para arquivo. Tudo fica só na memória do
servidor e some quando a pessoa sai ou a sala fecha (a sala fecha quando todos
saem). O servidor não guarda registro de uso.

## O que fica no seu computador

Na pasta `%APPDATA%\Colae`: seu nome, sua foto, suas configurações, a lista
das últimas salas em que você entrou e as suas **salas fixas** (com o código
completo e o nome da sala, para você voltar com um clique). Nada disso é
enviado a ninguém. Para apagar, é só apagar a pasta.

## Recado e conexões

O recado que você deixa na sala e a lista de com quem a sua voz está
conectada (com uma indicação de qualidade) vão **criptografados** com a chave
da sala, como o seu nome. O servidor guarda só o texto trancado, na memória,
enquanto você está na sala.

O **teste de conexão** (Configurações) pergunta o seu endereço público a dois
servidores STUN públicos (Google e Cloudflare), os mesmos que o Colaê já usa
para conectar as pessoas. Nada é enviado ao servidor do Colaê.

## Salas fixas (convites que não vencem)

Quando todos saem, a sala some do servidor, como sempre. Se alguém entrar de
novo pelo convite, o Colaê **recria a sala com o mesmo código**. O servidor
continua sem guardar nada entre uma vez e outra, e nunca recebe o segredo do
convite. Para garantir que só quem tem o convite inteiro entra numa sala
recriada, o programa manda ao servidor um **comprovante** tirado da chave da
sala, que é de mão única: o servidor consegue conferir, mas não consegue
voltar à chave.

**Gerar link novo** (botão ao lado do alfinete) sorteia um código e um segredo
novos. O código novo vai para os outros trancado com a chave da sala, então o
servidor também não fica sabendo. A sala antiga para de aceitar gente na hora,
e quem está nela passa sozinho para a nova.

## Servidor

O servidor de sinalização é o arquivo `signaling/signaling_server.py` deste
repositório — dá para conferir o que ele faz linha por linha. Por padrão ele
não registra IPs nem códigos de sala nem no log da hospedagem.

Prefere não usar o servidor público? Hospede o seu (veja `HOSPEDAR.md`) e
escolha-o em Configurações → Geral → Servidor de sinalização.

## Contato

Dúvidas sobre privacidade: abra uma issue em
https://github.com/Nikao1/Colae/issues
