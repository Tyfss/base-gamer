# Política de privacidade do Base Gamer

O Base Gamer liga o seu PC ao seu celular para você jogar. Ele **não tem conta, não coleta dados de uso, não tem
propaganda e não manda nada para os desenvolvedores**.

## O que fica entre o PC e o celular
- Imagem, som, comandos do controle, mouse e teclado vão **direto do PC para o celular** (ou o contrário),
  cifrados (AES-256 + HMAC-SHA256), com chaves criadas no pareamento pelo QR code.
- O celular guarda os PCs pareados e as chaves dele. O PC guarda a lista de celulares autorizados (protegida
  pelo Windows/DPAPI) e um registro técnico em `%APPDATA%\BaseGamer\log.txt`, que não sai do PC.
- O endereço físico da placa de rede do PC (MAC) vai para o celular, só para o recurso "Ligar o PC" (Wake-on-LAN).
- O resumo da sessão (números de desempenho e modelos do PC e do celular) fica no celular e só é enviado se
  você tocar em COMPARTILHAR.

## Serviços de terceiros (só para "jogar fora de casa")
Para o celular achar o PC pela internet sem configurar o roteador, o Base Gamer usa:
- **ntfy.sh** (serviço público de mensagens): troca recados **cifrados e assinados** com os endereços de internet
  do PC e do celular. O ntfy.sh vê o endereço IP de quem envia, não o conteúdo.
- **Servidores STUN do Google (stun.l.google.com) e da Cloudflare (stun.cloudflare.com)**: dizem a cada aparelho
  qual é o endereço dele na internet. Eles veem o endereço IP.
- **O seu roteador (UPnP/NAT-PMP)**: o PC pede ao roteador da casa para abrir a porta do jogo enquanto o Base
  Gamer está aberto.

Nenhum dado do jogo passa por esses serviços. Para desligar tudo isso, desmarque **"Permitir jogar fora de casa"**
na aba FORA DE CASA do programa do PC; aí o Base Gamer funciona só na rede de casa.

No celular, o leitor de QR code é o do Google Play Services (abre a câmera numa tela do Google; o app não recebe
permissão de câmera).

## Mudanças no sistema
O instalador do PC instala, se você deixar marcado: o driver do controle virtual (ViGEmBus), a tela virtual
(Virtual Display Driver) e uma regra no firewall do Windows para o Base Gamer. Tudo é removido pelo desinstalador
("Desinstalar Base Gamer", no menu Iniciar ou em Configurações > Aplicativos).

## Contato
Dúvidas ou problemas: abra uma "issue" no repositório do projeto no GitHub.
