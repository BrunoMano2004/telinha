**Telinha no Discord — especificação de implementação para Claude**

Documento preparado em 15/11/2026, a partir do projeto em `/home/nikoon/Projects/telinha`, versão 0.4.0, commit `b79dc27`. Reinspecione o código antes de implementar: ele pode ter mudado. Este documento define trabalho novo; nomes de rotas, comandos e arquivos propostos abaixo ainda não existem, salvo indicação explícita.

**1. Instrução para o agente que implementará**

Implemente uma integração do Telinha com Discord Activities seguindo esta especificação. Trabalhe no repositório existente, leia as instruções locais e preserve alterações do usuário. Entregue código executável, configuração de desenvolvimento, testes relevantes, documentação de operação e relatório das validações feitas. Não entregue apenas uma simulação de interface.

Execute por etapas pequenas e verificáveis. Comece pela prova de reprodução no Discord antes de aprofundar a integração. Quando uma etapa exigir credenciais ou interação humana, conclua as partes independentes e descreva exatamente a informação ou ação que falta. Não invente credenciais, resultados de testes, endpoints do Discord ou compatibilidade de codecs.

Esta especificação autoriza implementação e testes locais. Criação de infraestrutura paga, publicação pública e acesso à conta do Discord dependem das instruções do dono do projeto no ambiente de execução. Prepare os artefatos e instruções necessários sem tratar a implantação como já realizada.

**2. Produto e escopo da primeira versão completa**

O usuário continua capturando sua tela pelo aplicativo Telinha, em Linux ou Windows. Seus amigos abrem uma Activity dentro do Discord, veem as telas da jam em grade, selecionam uma tela e escutam somente o áudio daquela tela. A conversa de voz continua sendo a chamada normal do Discord.

Entregar na v1:

- Activity para Discord desktop e web, com identidade do Discord e autorização de acesso à instância.
- Associação explícita de uma jam existente a uma instância da Activity.
- Player em modo relé obrigatório, com grade, foco, volume, mudo, reconexão e diagnóstico.
- Serviço hospedável com endereço fixo, responsável por autenticação, associação e encaminhamento de mídia.
- Integração no binário Rust, interface Windows e interface Caelestia.
- Desvincular a Activity, encerrar a visualização e preservar os controles locais de moderação.
- Procedimentos reproduzíveis de teste e implantação.

Dimensionamento inicial: uma implantação de processo único, uma jam por instância da Activity e uma associação ativa por jam. Validar primeiro um transmissor/dois espectadores; depois duas telas/quatro espectadores. Os limites existentes do Telinha continuam sendo respeitados. Não anunciar capacidade além da medida.

Ficam para evolução posterior: mobile homologado, bot com slash commands, captura dentro da Activity, compartilhamento nativo Go Live, gravação, histórico de sessões, monetização, sincronização obrigatória da tela selecionada entre espectadores, cluster e otimização de uma única cópia de mídia por transmissor/camada.

Quem quiser transmitir outra tela usa o Telinha e o fluxo atual `--join`, com o link fornecido pelo anfitrião. A v1 não entrega automaticamente a chave da jam a todos os espectadores. A Activity pode explicar como participar como transmissor, mas não deve apresentar um botão que prometa iniciar captura sem suporte implementado.

**3. Fatos verificados e questões abertas**

Confirmado no repositório:

- Backend nativo Rust, Tokio, Axum e GStreamer; páginas em HTML/JavaScript.
- `web/jam.html` aceita `relay` na query e solicita `watch` com `mode: "relay"`.
- `web/common.js` contém `RelayPlayer`, H.264 via `VideoDecoder` e Opus via `AudioDecoder`/Web Audio.
- `src/jam.rs` recebe espectadores em `/ws` e apresentadores remotos em `/pub`.
- `src/room.rs` administra sessões e encaminha mídia sem decodificar.
- `src/publisher.rs` abre sessões de relé usando `Streamer::add_tunnel_viewer`.
- O túnel atual é um Quick Tunnel com origem aleatória `*.trycloudflare.com`.
- `src/main.rs` já controla bitrate, fps, áudio, expulsão, bloqueio e encerramento por stdin.
- A qualidade automática já considera descartes das filas do túnel. Ela não está limitada a RTCP, mas ainda não enxerga necessariamente congestionamento após um novo serviço intermediário.
- A moderação atual pode bloquear por identificador de cliente OU IP; isso precisa de tratamento especial para espectadores vindos do mesmo serviço.

Confirmado na plataforma: Activities utilizam um iframe, SDK e proxy; o caminho documentado não suporta WebRTC e admite WebSocket. Portanto não depender de WebRTC, TURN ou WebTransport dentro da Activity. [Fonte oficial de rede](https://docs.discord.com/developers/activities/development-guides/networking).

Ainda precisa de validação real: H.264/Opus nos clientes Discord usados pelo grupo, continuidade de WebSocket binário pelo proxy, áudio após interação, comportamento em segundo plano e latência. Tratar isso como bloqueio de homologação, não como impossibilidade de escrever o restante do código.

**4. Arquitetura escolhida**

Usar três componentes:

| Componente | Responsabilidade | Tecnologia proposta |
|---|---|---|
| Telinha nativo | Captura, codificação, sala original e moderação | Rust existente |
| Serviço da Activity | OAuth, validação de instância, associação e ponte de mídia | Rust/Axum/Tokio, pacote independente sem GStreamer |
| Activity | Interface, integração com Discord e reprodução | TypeScript, Vite e Embedded App SDK; interface leve |

Não introduzir React apenas para essa integração. Reaproveitar o comportamento e o estilo do player atual. Extrair o player comum para módulo reutilizável se isso reduzir duplicação sem quebrar as páginas existentes.

Fluxo de mídia da v1:

```mermaid
flowchart LR
    P[Apresentadores da jam] --> H[Telinha anfitrião]
    H -->|H.264 e Opus por WebSocket| T[Túnel público do anfitrião]
    T --> S[Serviço da Activity]
    S --> D[Proxy do Discord]
    D --> V[Player de cada espectador]
```

Para a tela do anfitrião, a captura começa no próprio H. Para telas de outros apresentadores, a jam usa o relé existente até H. A conexão de controle do Telinha ao serviço é separada, de saída, por WSS; não transporta vídeo na v1.

O serviço abre uma conexão upstream independente com o anfitrião para cada espectador autorizado. Isso preserva o protocolo da jam e a escolha individual de tela/camada. O serviço não decodifica nem recodifica mídia. Não implementar fan-out compartilhado nesta fase, pois exige outra administração de assinaturas, camadas e keyframes.

A Activity acessa somente o domínio estável do serviço via URL Mapping. Ela nunca tenta conectar diretamente no `trycloudflare.com` recebido do anfitrião. O servidor conhece a origem dinâmica e faz essa conexão do lado servidor.

**5. Consequências e limites da arquitetura**

- O serviço participa do tráfego de vídeo e precisa de banda, não apenas hospedagem de página estática.
- O caminho tem mais intermediários que o WebRTC direto. Não prometer a mesma latência do modo normal.
- Uma cópia codificada pode continuar sendo transmitida várias vezes. A v1 não reduz automaticamente o upload do anfitrião.
- Exemplo de dimensionamento: uma tela de 6 Mbps vista por quatro pessoas exige aproximadamente 24 Mbps de saída de vídeo do serviço, além de áudio/protocolo. Isso equivale a cerca de 10,8 GB por hora em unidades decimais. A entrada do serviço e o upload do anfitrião também refletem as cópias individuais.
- O serviço passa a ser um intermediário confiável com acesso aos bytes codificados. TLS protege os trechos; isso não é criptografia ponta a ponta contra o operador do serviço.
- Não armazenar mídia nem gravar transmissões.
- Se o anfitrião encerrar o Telinha, a jam termina para a Activity.

**6. Fluxo completo do anfitrião**

1. Inicia uma jam no Telinha com link público, como já faz hoje.
2. Abre a Activity Telinha no Discord e autoriza sua identificação.
3. A Activity oferece “Conectar minha jam” e mostra um código temporário, por exemplo `ABCD-EFGH`.
4. No aplicativo Telinha, escolhe “Conectar ao Discord” e informa o código.
5. O Telinha abre uma conexão WSS de controle com o serviço e apresenta os dados da jam e uma credencial de ponte restrita.
6. A Activity mostra a jam candidata e pede ao dono que confirme a associação. Isso é uma confirmação do produto, para evitar conectar a tela errada.
7. O serviço verifica a origem e a credencial, associa a jam à instância e informa que ela está pronta.
8. Os participantes autorizados começam a receber o estado da sala e podem assistir.

O código deve ter validade curta, uso único, limitação de tentativas e consumo atômico. Sugestão inicial: oito caracteres aleatórios sem caracteres ambíguos, cinco minutos e limites por usuário/código/origem. Depois da associação, usar credenciais aleatórias longas; o código curto não serve como senha permanente.

Permitir conectar uma jam já em andamento sem reiniciar a captura. Cancelar associação não deve encerrar a jam normal. “Desconectar do Discord” fecha somente a integração; “Parar transmissão” mantém a semântica atual do aplicativo.

**7. Fluxo dos espectadores e identidade**

Ao abrir a Activity: inicializar SDK, autenticar, validar participação na instância no servidor e solicitar o estado da associação. Se ainda não houver jam, mostrar “Aguardando alguém conectar uma jam”. A entrada de espectadores não concede automaticamente propriedade da sala.

Com a jam disponível, mostrar as telas, preservar grade/foco/solo e deixar cada pessoa escolher o que assiste. Som apenas da tela selecionada. Disponibilizar “Ativar som” por gesto explícito; autenticação automática não substitui o gesto necessário ao AudioContext.

Usar nome e ID obtidos por autenticação verificável. Nomes de apresentadores nativos continuam sendo os nomes informados ao Telinha e não devem receber selo de identidade Discord verificada sem vínculo adicional.

O código de associação vincula a máquina ao usuário autenticado que o criou. Se outra pessoa já vinculou uma jam à instância, não sobrescrever a associação. Somente o proprietário pode desconectar/substituir a associação. Se o proprietário fecha a Activity mas o anfitrião permanece conectado, os espectadores existentes podem continuar; o dono recupera os controles ao retornar à mesma instância.

**8. Autenticação e autorização no Discord**

Implementar o fluxo documentado do Embedded App SDK: `ready`, `authorize`, troca do código no servidor e `authenticate`. Solicitar inicialmente `identify`; acrescentar permissões apenas quando houver necessidade concreta e documentada. Usar o mecanismo de correlação/estado compatível com esse fluxo, transações com expiração e código de uso único. Não copiar sem revisão exemplos com estado vazio. [Ciclo de autenticação](https://docs.discord.com/developers/activities/how-activities-work).

O client secret fica exclusivamente no serviço. O access token necessário ao SDK pode existir em memória no frontend; não persistir tokens OAuth ou credenciais de transmissão em localStorage. Criar uma sessão própria do serviço para as APIs. Não depender exclusivamente de cookies de terceiros em iframe: usar bearer em memória e tickets curtos de uso único para abrir WebSockets, transmitidos na primeira mensagem.

Para autorização, usar a API oficial `GET /applications/{application_id}/activity-instances/{instance_id}`, com o Bot token da mesma aplicação no servidor. Verificar aplicação, instância ativa e presença do ID autenticado no campo `users`. A origem do usuário deve ser validada via OAuth, nunca por `user_id` declarado pelo navegador. [Objeto e participantes da instância](https://docs.discord.com/developers/resources/application#get-application-activity-instance).

Isso exige configurar `DISCORD_BOT_TOKEN`, mas não exige desenvolver um bot conectado ao Gateway, à voz ou enviando mensagens. O `instanceId` organiza a sala, porém não funciona como segredo ou prova de participação. A documentação recomenda a API para verificar o acesso. [Verificação oficial](https://docs.discord.com/developers/activities/development-guides/multiplayer-experience#preventing-unwanted-activity-sessions).

Revalidar antes de emitir ticket, nas operações sensíveis e periodicamente nas conexões longas. Usar cache por instância, não uma chamada por espectador a cada quadro. Valores iniciais: cache de cinco segundos e revalidação a cada quinze segundos. Respeitar 429 e Retry-After. Para falha temporária do Discord, novas autorizações falham fechadas; conexões já verificadas têm tolerância máxima configurável de trinta segundos, depois são suspensas. Remoção confirmada fecha imediatamente a mídia.

Não confiar na lista de participantes que o cliente informa, nos parâmetros de URL, em nome, `guildId` ou `channelId` sem validação. Cabeçalhos assinados do proxy podem ser uma defesa adicional, mas não são necessários para substituir a autenticação escolhida nesta v1.

**9. Credencial restrita no Telinha nativo**

Adicionar, somente quando a integração estiver habilitada em uma jam:

- `GET /discord/probe`: prova autenticada de que esta origem pertence à integração ativa; responde versão, identificador da jam e desafio esperado. Sem dados da tela.
- `GET /discord/ws`: upgrade WebSocket de espectador para a jam, reutilizando a lógica de `handle_member` com contexto de ponte autenticada.

Ambas exigem `Authorization: Bearer <bridge_token>` no pedido feito pelo serviço. Gerar o token no processo nativo com pelo menos 256 bits de aleatoriedade. Ele é enviado ao serviço pelo canal TLS de controle, guardado em memória e revogado ao desconectar. Não colocá-lo na query, stdout ou logs.

Essa credencial permite assistir pela rota dedicada; ela não permite usar `/pub`, controlar captura ou obter a chave `k` do link normal. As rotas normais continuam com sua autorização atual. A credencial de ponte não deve ser aceita nelas.

O Telinha envia ao serviço somente a origem pública, sem a query `k`, o token restrito e um desafio aleatório da sessão. O serviço valida o desafio por `/discord/probe` após aprovação do dono. O serviço nunca precisa armazenar a chave completa da jam para exibir as telas.

`/discord/ws` deve exigir relé e aceitar somente ações de espectador previstas. Identidade nesse contexto vem do serviço autenticado; preservar a distinção entre cliente web normal e conexão confiável da ponte. Não permitir que uma flag enviada a `/ws` normal ative esse contexto.

**10. Origem dinâmica e proteção do servidor intermediário**

Como o serviço fará conexões a uma origem indicada por outro processo, restringir o destino deliberadamente:

- Na configuração padrão, aceitar apenas HTTPS em porta 443, origem com subdomínio válido de `trycloudflare.com`, sem userinfo, fragmento ou caminhos arbitrários.
- Construir internamente os caminhos fixos `/discord/probe` e `/discord/ws`; nunca aceitar URL completa de proxy do espectador.
- Desativar redirecionamentos. Validar DNS e IP usado na conexão; rejeitar loopback, privados, link-local, reservados e metadata, em IPv4/IPv6. Evitar a corrida de validar uma resolução e conectar usando outra.
- Manter validação TLS de hostname e certificado. Fazer a conexão com o destino validado preservando SNI/Host.
- Para hospedagem própria com outro domínio, usar allowlist administrativa de hosts exatos; não liberar destinos arbitrários.
- Loopback só pode ser permitido em perfil explícito de desenvolvimento local, desativado por padrão e recusado na configuração de produção.
- Aplicar timeouts, limites por sala/conta e expiração a registros incompletos. Não encaminhar credenciais do usuário ou do Discord ao anfitrião.

O bridge token apresentado a uma origem deve pertencer àquele registro. Mudança de origem exige novo registro/validação, não uma edição silenciosa de destino durante a conexão.

**11. Correção obrigatória na identidade e no bloqueio por IP**

Hoje `src/viewers.rs` bloqueia clientes por identificador OU IP. Todos os espectadores encaminhados pelo serviço podem aparecer com o mesmo IP. Bloquear um deles pelo mecanismo atual pode bloquear o grupo inteiro.

Para `/discord/ws`, fornecer ao registro um identificador estável por usuário e jam, derivado no serviço, por exemplo HMAC da chave de identidade do serviço sobre `jam_id` e `discord_user_id`, codificado em hex compatível com o limite atual de 64 caracteres. Não usar o ID aleatório controlado pelo browser. O IP efetivo nesse contexto deve ficar vazio/não aplicável para bloqueio; nunca usar o IP compartilhado do serviço como identidade de um espectador.

As rotas normais mantêm o comportamento atual. O registro deve permitir exibir “Discord” como origem. O serviço deve reproduzir bloqueio/expulsão na experiência da Activity e não reconectar automaticamente depois de uma decisão explícita de moderação.

Não transmitir aos outros espectadores os IPs, tokens, chaves ou eventos administrativos completos. Se for necessário informar ao serviço o ID local do espectador para sincronizar moderação, usar um evento reservado à ponte e removê-lo antes de encaminhar mensagens ao frontend.

**12. Contratos HTTP e WebSocket do serviço**

As rotas abaixo são do serviço novo. Os caminhos que a Activity usa através do proxy devem ser resolvidos por uma função central de URL, conforme o SDK/documentação vigente. Não concatenar `location.search` inteiro nos pedidos: ele contém contexto do Discord, não somente parâmetros do Telinha.

| Rota proposta | Acesso | Finalidade |
|---|---|---|
| `GET /healthz` | Público, resposta mínima | Processo ativo |
| `GET /readyz` | Público, resposta mínima | Configuração e dependências internas prontas |
| `POST /api/auth/start` | Público com limites | Criar transação OAuth curta |
| `POST /api/auth/exchange` | Transação válida | Trocar código, validar usuário e criar sessão própria |
| `POST /api/auth/logout` | Sessão própria | Revogar a sessão do serviço e seus tickets |
| `GET /api/instances/{instanceId}` | Usuário participante | Estado sanitizado e capacidades autorizadas |
| `POST /api/instances/{instanceId}/pairings` | Participante elegível | Criar tentativa de associação, sem substituir uma ativa |
| `GET /api/pairings/{pairingId}` | Criador autenticado | Consultar candidato/expiração |
| `POST /api/pairings/{pairingId}/approve` | Criador autenticado | Confirmar a máquina candidata e concluir vínculo |
| `DELETE /api/pairings/{pairingId}` | Criador autenticado | Cancelar tentativa |
| `DELETE /api/instances/{instanceId}/binding` | Proprietário | Desvincular e revogar acessos à ponte |
| `POST /api/instances/{instanceId}/ws-tickets` | Participante autorizado | Emitir ticket único para visualização ou eventos |
| `GET /api/events` | Ticket na primeira mensagem | Eventos de associação e estado, sem ocupar vaga na jam |
| `GET /api/viewer` | Ticket na primeira mensagem | Ponte de mídia individual |
| `GET /api/native` | Código/credencial na primeira mensagem | Canal de controle do anfitrião |

Não usar corpos GET, tokens permanentes em query ou confiar no Origin como autenticação. Validar Origin adicionalmente onde aplicável. WebSockets não autenticados recebem timeout curto, limite de conexões e nenhum dado da sala. Tickets sugeridos: 30 segundos, uso único e vinculados a usuário, instância, finalidade e versão da associação.

Exemplos de contratos internos propostos:

```json
{"type":"viewer_auth","protocol":1,"ticket":"<uso-unico>"}
```

```json
{
  "type":"native_register",
  "protocol":1,
  "pairing_code":"ABCD-EFGH",
  "jam_id":"<id-aleatorio-do-processo>",
  "local_presenter_client":"<client-do-apresentador-local>",
  "jam_protocol":1,
  "origin":"https://<host>.trycloudflare.com",
  "bridge_token":"<segredo-restrito>",
  "probe_nonce":"<desafio>",
  "name":"Minha jam",
  "telinha_version":"<versao-real>"
}
```

```json
{"type":"binding_state","state":"active","binding_generation":1}
```

O código temporário autoriza apenas apresentar um candidato pendente; a confirmação pelo criador ainda é necessária. Depois de aprovado, o serviço emite uma credencial longa de reconexão nativa, vinculada ao processo/jam/associação e com lease. Guardar em memória nos dois lados. Um registro não pode sobrescrever outro candidato ou binding sem transição autorizada.

Retornar erros estruturados: `AUTH_REQUIRED`, `NOT_IN_INSTANCE`, `PAIRING_EXPIRED`, `PAIRING_ALREADY_CLAIMED`, `BINDING_CONFLICT`, `HOST_OFFLINE`, `ROOM_FULL`, `ROOM_LOCKED`, `BLOCKED`, `UNSUPPORTED_CODEC`, `PROTOCOL_MISMATCH`, `RATE_LIMITED` e `UPSTREAM_UNAVAILABLE`. Preservar os códigos já usados pela jam e traduzi-los no adaptador, sem expor detalhes internos ao usuário.

Todas as operações mutáveis devem ter regras de idempotência. Aprovar duas vezes a mesma tentativa deve retornar o vínculo já criado ou erro determinístico; nunca criar duas conexões proprietárias. Use geração da associação para invalidar tickets e conexões de um vínculo antigo.

**13. Modelo de dados e ciclo de vida**

Manter estado efêmero em memória na v1; um processo é o limite operacional inicial. Não há necessidade de PostgreSQL ou Redis para sessões que só existem enquanto a transmissão está ativa.

| Entidade | Campos mínimos |
|---|---|
| `AuthTransaction` | ID, estado/correlação, expiração, consumida |
| `UserSession` | ID opaco, usuário Discord verificado, expiração, revogada |
| `Pairing` | ID, hash do código, criador, instância, candidato, status, expiração |
| `NativeConnection` | ID, jam, origem validada, bridge token em memória, heartbeat, geração |
| `Binding` | Instância, proprietário, jam, conexão nativa, estado, geração |
| `WsTicket` | Hash, usuário, instância, finalidade, geração, validade, consumido |
| `ViewerConnection` | Usuário, instância, upstream, assinaturas, bytes/fila, motivo de encerramento |

Identificadores Discord são strings; não converter snowflakes para Number em JavaScript. Credenciais devem ser aleatórias, comparadas de forma apropriada, e armazenadas como hash quando não houver necessidade de recuperar seu valor. O bridge token precisa ser recuperável em memória para autenticar upstream.

Estados da associação: `waiting`, `pairing`, `verifying`, `active`, `reconnecting`, `disconnected`, `ended`, `error`. Estados do espectador: `authenticating`, `waiting_for_jam`, `connecting`, `watching`, `muted`, `reconnecting`, `removed`, `blocked`, `unsupported`.

Regras de ciclo de vida:

- Heartbeat nativo sugerido a cada dez segundos, desconexão considerada perdida após trinta segundos.
- Quando o controle nativo cai, suspender novos acessos; permitir uma janela curta de recuperação da mesma associação. Ao expirar, fechar mídia e invalidar credenciais/tickets.
- Quando upstream de um espectador cai, reconectar com backoff e jitter: aproximadamente 1, 2, 4, 8 e máximo 15 segundos. Revalidar autorização e recriar assinaturas/decoders.
- `kicked`, `blocked`, `ended`, revogação e desvinculação são estados terminais para aquela tentativa: não entrar em loop de reconexão.
- Instância encerrada não deve herdar automaticamente a jam quando surgir outra instância no mesmo canal. O dono faz novo vínculo.
- Reinício do serviço perde bindings/tickets/sessões. A interface deve mostrar isso e orientar nova autenticação/associação; não simular persistência inexistente.
- Desligamento gracioso fecha upstreams e tarefas, comunica indisponibilidade e libera memória/segredos.

**14. Ponte de mídia e protocolo da jam**

Reaproveitar o protocolo real, documentando exemplos a partir dos tipos Rust atuais. Não criar formatos incompatíveis por aproximação.

Na jam, o pacote enviado ao espectador é:

```text
[sid: u32 big-endian][kind: u8][pts_us: u64 big-endian][payload]
```

O cabeçalho tem 13 bytes. `kind=1`: quadro-chave H.264; `kind=2`: quadro dependente H.264; `kind=3`: pacote Opus. O caminho de apresentador remoto usa outro prefixo, com ID de sessão de 64 bits; esse formato não deve ser confundido com o do espectador. A v1 conecta o serviço à rota de espectador e preserva os 13 bytes e payload.

O serviço gera o `hello` upstream usando a identidade verificada. O frontend não encaminha um `hello` arbitrário. Depois disso, aceitar somente mensagens de espectador suportadas, como `watch`, `unwatch` e `keyframe`, sempre no escopo da própria conexão. Rejeitar `signal`/WebRTC na Activity, comandos administrativos e tentativa de assumir papel de apresentador. Forçar `mode: "relay"` no serviço e no endpoint nativo dedicado.

O estado `room` da jam continua sendo a fonte das telas disponíveis. A Activity não inventa sua própria lista de apresentadores. O `sid` pertence a cada conexão; não reutilizar IDs de outro espectador. Ao reconectar, destruir sessões antigas e criar novas.

Manter camada baixa na grade e alta na tela selecionada, conforme o comportamento existente. Preservar áudio só da camada/tela apropriada, impedir áudio simultâneo de duas telas durante transições e liberar streams/decoders antigos ao trocar de camada.

**15. Filas, congestionamento e desempenho**

Não encaminhar mídia por filas sem limite. Definir limites por conexão em bytes, quantidade e idade dos itens. Valores iniciais a ajustar com medições: JSON até 64 KiB, quadro binário até 8 MiB, fila de mídia até 16 MiB e alvo de espera até 250 ms. Pacote acima do limite é erro explícito, nunca truncamento. Documentar a consequência desses limites para resoluções maiores.

Desabilitar compressão WebSocket de mídia já comprimida. Priorizar mensagens de controle, limitar frequência de keyframes e preservar a semântica de decodificação:

- Ao descartar vídeo de uma sessão, não enviar quadros dependentes dessa sessão até receber novo quadro-chave válido.
- Pedir keyframe com limite, por exemplo um pedido por segundo por sessão; o anfitrião também deve limitar solicitações agregadas para evitar tempestades.
- Medir a idade pela chegada ao serviço e relógio monotônico. O PTS do encoder não é um relógio global que permita medir atraso ponta a ponta diretamente.
- Se buffers TCP/OS/proxy já acumularem atraso irrecuperável, fechar/reabrir a sessão com diagnóstico. Não alegar que limpar uma fila da aplicação limpa buffers externos.
- Um espectador lento não pode bloquear as tarefas dos outros. Impor deadline em escrita e contabilizar atrasos/descartes por cliente.
- Congestionamento de áudio precisa de tratamento próprio; áudio não depende de keyframe de vídeo.

A qualidade automática do Telinha já acompanha descartes locais. O serviço intermediário cria outra etapa de congestionamento que pode não aparecer nesses contadores. Na v1, exibir essa limitação, medir filas/descartes do serviço e oferecer orientação para reduzir qualidade nos controles nativos. Um novo algoritmo de feedback remoto pode ser etapa posterior, mas não anunciar que a adaptação atual já cobre o caminho inteiro.

Começar as medições com 30 fps e bitrate conservador, por exemplo 3–4 Mbps, sem alterar silenciosamente o padrão do modo normal. Resolução do teste deve ser explicitamente controlada pela fonte/captura suportada; não inventar flags de resolução inexistentes.

**16. Player e interface da Activity**

Implementar telas reais para: autorização, espera por jam, associação por código, confirmação da máquina, grade, foco/solo, reconexão, sessão encerrada e incompatibilidade de codec.

Elementos essenciais: nomes das telas, indicador de transmissão pausada, seletor de tela, volume, mudo, “Ativar som”, status discreto e detalhes técnicos expansíveis. Controles do dono: conectar, cancelar e desvincular a jam. Moderação completa continua disponível nas interfaces nativas na v1; não expor botões administrativos sem contrato implementado.

Preservar o visual do Telinha e textos em português. Suportar teclado, foco visível, rótulos acessíveis, janela pequena e zoom. Tratar fullscreen como capacidade: usar API compatível com o contexto e fallback de expansão interna quando não permitido. Não exigir fullscreen para usar o produto.

Antes de assistir, verificar `VideoDecoder`, `EncodedVideoChunk`, suporte H.264 via `isConfigSupported`, `AudioDecoder` e configuração Opus. Separar “vídeo incompatível” de “áudio incompatível”. Na falha de áudio, permitir vídeo com aviso específico; na falha de vídeo, mostrar diagnóstico e orientação honesta, sem carregar eternamente.

Não iniciar `RTCPeerConnection` nem para tentar fallback dentro da Activity. Para o modo web normal do Telinha, preservar o WebRTC existente.

Ao autenticar automaticamente, criar/retomar áudio a partir de gesto real. Suspender ou limpar áudio antigo em desconexão e respeitar a intenção de mudo/volume ao reconectar. Detectar mudança de visibilidade e retomar com keyframe, evitando reproduzir uma fila antiga ao voltar.

A própria tela do anfitrião deve poder ficar oculta/muda para ele. Vincular a identidade do proprietário ao `client` do apresentador local por metadado autenticado do registro nativo, não por comparação de nomes. Conservar a exclusão atual de áudio de aplicativos de chamada. Não prometer que Discord web é separável de outros sons do mesmo navegador: essa limitação já existe no Telinha.

**17. Integração no binário e nas interfaces nativas**

Adicionar módulo `src/discord.rs` ou equivalente contendo estado, registro, reconexão, credenciais e endpoint de ponte. Evitar colocar toda essa lógica no `main.rs`.

Interface de terminal proposta:

```text
telinha --jam --tunnel --audio --discord-code ABCD-EFGH

# Comandos novos por stdin, durante uma jam já iniciada:
discord connect ABCD-EFGH
discord disconnect
discord status
```

Esses comandos são novos. O CLI deve rejeitar combinação com modo incompatível, como tentar conectar `--join` como se fosse anfitrião. O serviço tem URL configurável com HTTPS em produção; não embutir um domínio fictício como se estivesse publicado. Não aceitar comandos remotos genéricos, strings de shell ou encaminhamento irrestrito ao stdin.

Eventos novos propostos:

```text
@discord {"state":"connecting"}
@discord {"state":"awaiting_confirmation"}
@discord {"state":"active","viewers":2}
@discord {"state":"error","code":"PAIRING_EXPIRED","message":"O código expirou."}
```

Não incluir códigos temporários, credenciais, tokens ou URLs autenticadas nos eventos de diagnóstico. Preservar formatos existentes de `@jam`, `@room`, `@viewers`, `@quality` etc.; acrescentar campos opcionais apenas quando necessário e atualizar consumidores.

No Windows: atualizar `windows/ui.html` e `windows/telinha.cpp` para conectar/desconectar, mostrar status e impedir abertura automática redundante do player externo quando o usuário escolheu esse fluxo. Na integração Caelestia: atualizar serviço QML, card e página de configurações correspondentes. O modo normal continua abrindo a jam como hoje.

Como o serviço não possui runtime GStreamer, alterações de build do servidor não devem obrigar instalar GStreamer no container. Como as UIs nativas usam stdout/stdin, o instalador existente deve continuar compilando e empacotando o binário normalmente.

**18. Organização dos arquivos e dependências**

Estrutura sugerida, adaptável após inspeção do repositório:

```text
src/
  discord.rs                       # integração no processo nativo
  main.rs                          # argumentos, rotas e despacho
  jam.rs                           # contexto autenticado da ponte
  viewers.rs                       # identidade e bloqueio corretos
web/
  common.js                        # player reaproveitável, ou módulo extraído
  jam.html                         # compatibilidade com a jam atual
discord/
  activity/
    package.json
    package-lock.json
    src/                           # SDK, auth, estado, transporte, player e UI
  server/
    Cargo.toml
    Cargo.lock
    src/                           # auth, discord_api, pairing, native, relay
  deploy/
    Dockerfile
    compose.yaml
    Caddyfile                      # exemplo de TLS/WebSocket
  .env.example
  README.md
docs/
  discord-activity-plano.md         # esta especificação
  discord-protocol.md              # contratos implementados
  discord-testing.md               # roteiro e evidências reais
  discord-operations.md            # implantação, capacidade e diagnóstico
```

O pacote Rust do serviço deve ser independente na primeira etapa. Não converter todo o repositório em workspace sem necessidade; usar `--manifest-path` para build/test. Caso compartilhe schemas, um pequeno pacote sem dependências de captura é aceitável. Não importar `App`, `Room` ou código de captura no serviço se isso arrastar GStreamer.

No frontend, usar versões compatíveis verificadas no início da implementação e lockfile. No servidor, aproveitar a experiência do projeto com Axum/Tokio, usando cliente HTTPS com TLS, timeouts e validação de destino. Justificar dependências novas; não reescrever manualmente OAuth, TLS ou primitivas criptográficas.

Se extrair `RelayPlayer`, garantir que tanto a Activity quanto as páginas legadas usem a mesma implementação. O build nativo não deve passar a depender de npm durante instalação normal sem uma decisão explícita e atualização de todos os empacotadores. Uma alternativa é manter um módulo web compartilhado diretamente consumível pelo navegador e pelo Vite.

**19. Configuração e implantação**

Variáveis propostas para o serviço:

```text
DISCORD_APPLICATION_ID=
DISCORD_CLIENT_SECRET=
DISCORD_BOT_TOKEN=
PUBLIC_BASE_URL=
LISTEN_ADDR=127.0.0.1:8081
SESSION_SIGNING_KEY=
IDENTITY_HMAC_KEY=
ALLOWED_NATIVE_ORIGIN_SUFFIX=trycloudflare.com
ALLOWED_NATIVE_ORIGIN_HOSTS=
MAX_ACTIVE_BINDINGS=10
MAX_VIEWERS_PER_BINDING=4
MAX_TOTAL_VIEWERS=20
PAIRING_TTL_SECONDS=300
NATIVE_LEASE_SECONDS=30
ALLOW_LOOPBACK_UPSTREAM=false
```

Os números são limites iniciais de desenvolvimento/operação, não capacidade medida. O limite efetivo de espectadores é o menor entre serviço e jam. Reservar margem para overhead e para a quantidade de telas assinadas. A chave de assinatura só é necessária se a sessão escolhida a utilizar; eliminar variáveis sem uso em vez de fingir que estão implementadas. A chave HMAC de identidade deve ser estável na implantação.

Para o Telinha nativo, documentar configuração de URL do serviço e opção de desativar a integração. Para o frontend, somente ID público da aplicação e configuração pública de rotas. Nenhum segredo deve ter prefixo que o bundler exporte ao navegador.

Implantação inicial: um serviço em VPS/container com domínio fixo, TLS e suporte a WebSockets duradouros; arquivos da Activity servidos na mesma origem. Proxy reverso com upgrade habilitado, buffering adequado e timeouts compatíveis. Dimensionar e verificar a oferta de hospedagem para tráfego contínuo de mídia; não presumir que uma camada gratuita suporta a carga desejada.

No Developer Portal: criar aplicação de desenvolvimento separada, habilitar Activities, configurar o URL Mapping para o serviço, OAuth/redirect conforme o fluxo oficial e disponibilizar acesso aos testadores. Usar o comando padrão de abertura da Activity, sem inventar necessidade de slash command próprio. A configuração é explicada no [tutorial oficial](https://docs.discord.com/developers/activities/building-an-activity).

Para homologar, testar através do proxy real. Um override local que ignore o proxy não comprova compatibilidade de produção. O Discord recomenda testes por túnel nesse contexto. [Desenvolvimento local](https://docs.discord.com/developers/activities/development-guides/local-development).

As condições de acesso a Activities em desenvolvimento e distribuição devem ser conferidas no portal vigente. Documentar quem precisa ser convidado como testador e quais limitações se aplicam, sem prometer acesso universal antes da configuração. [Distribuição e testadores](https://support-dev.discord.com/hc/en-us/articles/21204493235991-How-Can-Users-Discover-and-Play-My-Activity).

**20. Observabilidade, manutenção e privacidade operacional**

Logs estruturados com IDs internos de correlação, transições de estado, duração de conexão, versão do protocolo, erros de autenticação categorizados, bytes encaminhados, descartes e reconexões. Redigir automaticamente tokens, códigos, cookies, headers Authorization e queries autenticadas.

Métricas mínimas: bindings ativos, espectadores, conexões upstream, bytes de entrada/saída, filas em bytes/idade, quadros descartados por sessão, pedidos de keyframe, falhas de decode reportadas, RTT do controle, respostas 429 do Discord e memória do processo. Evitar IDs de usuários/salas como labels sem limite de cardinalidade.

O painel de diagnóstico do usuário mostra somente a própria conexão e dados públicos da jam. Métricas administrativas ficam em endpoint protegido/rede privada, sem expor segredos ou relações entre usuários. Não registrar payload de mídia.

Documentar limpeza por TTL, expiração de credenciais, reinício do serviço, rotação de segredos, atualização e rollback. Como a v1 é efêmera, rollback encerra associações e exige reconectar; a jam original continua independente do serviço.

**21. Etapas de implementação e critérios de passagem**

| Etapa | Trabalho | Critério para considerar concluída |
|---|---|---|
| 0 — Inspeção | Conferir código, instruções locais, dependências, comandos de build e estado do git | Mapa atualizado e baseline de validação registrado |
| 1 — Prova no Discord | SDK mínimo, página de diagnóstico, WS binário por proxy real, decoders H.264/Opus e fonte sintética do Telinha | Imagem e som em pelo menos um cliente Discord real; evidência e ambiente registrados |
| 2 — Serviço e identidade | OAuth, verificação da instância, sessões, tickets, estados e limites | Testes de usuário legítimo, usuário externo, token vencido e instância falsa passam |
| 3 — Associação nativa | Código, confirmação, canal WSS, probe, credencial restrita e endpoints nativos | Conecta uma jam real, revoga e reconecta sem reiniciar captura |
| 4 — Player completo | Ponte por espectador, grade/foco, camadas, áudio, backpressure, reconexão | Um transmissor/dois espectadores, escolhas independentes e moderação corretas |
| 5 — UIs nativas | Windows e Caelestia, status, conexão/desconexão e tratamento de erro | Fluxo sem terminal nas plataformas disponíveis e smoke checks preservados |
| 6 — Robustez | Testes de falha, segurança dos acessos, carga pequena e limpeza | Matriz crítica aprovada, sem crescimento de filas/memória sem limite |
| 7 — Empacotamento | Container, exemplos de ambiente, CI e documentação operacional | Build reproduzível e execução local documentada; situação da homologação declarada |

Na etapa 1, um protótipo local com origem de teste explicitamente permitida e credencial temporária é suficiente. Ele deve usar o proxy real e uma fonte sintética; não disponibilizar um proxy público sem autenticação para facilitar o teste. Criar esse ensaio de modo descartável ou claramente isolado da configuração de produção.

Se os codecs não funcionarem em um cliente, registrar exatamente sistema, versão, codec e falha. Investigar alternativas apenas com evidência: WebCodecs com outra configuração ou um player alternativo podem ser avaliados, mas mudar codec exige suporte no encoder e medição de custo. Não escolher HLS/MediaRecorder como substituição silenciosa se isso mudar a latência do produto.

Sem acesso ao Discord do usuário, implementar testes de contrato e infraestrutura local, mas manter a etapa 1 como “homologação externa pendente”. Não declarar o objetivo final concluído apenas porque o frontend compilou ou um mock do SDK passou.

**22. Matriz de testes necessária**

Automatizar testes que protegem comportamento real, especialmente autorização, isolamento e limpeza. Não escrever testes que apenas repetem constantes da implementação.

| Área | Casos obrigatórios |
|---|---|
| OAuth/sessões | Código inválido/reutilizado, transação expirada, identidade forjada, logout e expiração |
| Instância | Usuário ausente de `users`, aplicação errada, instância inexistente, usuário removido durante a sessão, 429/timeout |
| Associação | Código vencido, tentativas limitadas, reivindicação simultânea, aprovação duplicada, não dono tentando sobrescrever, cancelamento durante validação |
| Tickets | Reutilização, finalidade errada, outra instância, associação antiga, expiração e timeout antes da autenticação WS |
| Origem upstream | IP privado, IPv6 local, hostname enganoso, userinfo, redirecionamento, resolução trocada e credencial enviada ao destino errado |
| Ponte nativa | Token errado/revogado, tentativa de usar bridge token em `/pub`, acesso com integração desativada e falsificação de contexto na rota normal |
| Protocolo | Frame menor que cabeçalho, kind desconhecido, sid inválido, pacote enorme, JSON inválido, excesso de assinaturas e spam de keyframe |
| Isolamento | Duas instâncias independentes; sid/credenciais de uma não permitem ler ou controlar outra |
| Moderação | Bloquear um usuário do Discord não bloqueia os demais pelo IP; o bloqueado não retorna com outro clientId do browser |
| Mídia | Entrar no meio da transmissão, novo keyframe, troca de camada, pausa/retomada, áudio único, desconexão com decoder aberto |
| Congestionamento | Um cliente lento não paralisa outro; descarte espera keyframe correto; fila/bytes/idade permanecem limitados |
| Ciclo de vida | Queda do túnel, controle nativo, serviço e internet; anfitrião encerra; Activity fecha; repetidas entradas/saídas |

Manter fixtures sintéticas de quadros ou uma fonte de teste que não capture conteúdo privado. Testes de backend podem usar um upstream falso com o protocolo real; testes de mídia devem incluir um encoder/decoder verdadeiro na etapa adequada. Mock de Discord valida tratamento de respostas, não compatibilidade com a plataforma.

Regressão no Telinha existente: compartilhamento individual normal; WebRTC direto; fallback de túnel; jam no navegador; `--join` entre Windows/Linux; troca de tela; áudio por aplicativo; expulsão/bloqueio normais; parada por ociosidade; comandos stdout/stdin; instalador Windows.

Matriz manual mínima: anfitrião Linux + espectador Discord Windows; anfitrião Windows + espectador Discord Linux; Discord web em navegador suportado; dois apresentadores e quatro espectadores, quando o ambiente permitir. Marcar explicitamente cada combinação não testada. Mobile permanece fora da homologação da v1.

Metas iniciais de medição, não promessas: primeira imagem em até três segundos após a assinatura em rede saudável; atraso de vídeo percebido abaixo de um segundo no cenário documentado; ensaio contínuo de trinta minutos sem acúmulo persistente de atraso ou memória. Se não alcançar, relatar números e gargalos. Medir atraso com relógio visual/teste controlado; não subtrair PTS de máquinas diferentes como se estivessem sincronizados.

Registrar resolução, fps, bitrate, encoder, SO, cliente Discord, número de telas/espectadores, rede, CPU, RAM, bytes e falhas. Comparar com baseline do Telinha para identificar custo introduzido pela integração.

**23. Comandos de validação e entregáveis**

Comandos sugeridos, a ajustar ao layout final e aos scripts realmente criados:

```bash
# Projeto nativo, com as dependências GStreamer disponíveis:
cargo fmt --check
cargo check
cargo test

# Serviço independente:
cargo fmt --manifest-path discord/server/Cargo.toml --check
cargo check --manifest-path discord/server/Cargo.toml
cargo test --manifest-path discord/server/Cargo.toml

# Activity, a partir de discord/activity:
npm ci
npm run typecheck
npm test
npm run build
```

Preservar os workflows existentes e acrescentar CI para serviço/frontend. Separar jobs que precisam de GStreamer dos que não precisam. Verificar licenças e empacotamento das dependências novas pelo processo usual do projeto. Compilar o instalador Windows no ambiente apropriado; não declarar compatibilidade Windows com base apenas em build Linux.

Entregáveis obrigatórios:

- Código da Activity, serviço e integração nativa, com arquivos de configuração de exemplo sem segredos.
- Fluxo funcional de autenticação, associação, visualização, desvinculação e encerramento.
- Contratos documentados e versionados; protocolo existente preservado ou migração explícita.
- Dockerfile/Compose e exemplo de proxy/TLS que iniciem o serviço real, sem stubs de produção.
- Instruções completas de Developer Portal, URL Mapping, OAuth, token do bot e testadores.
- Testes automatizados críticos e roteiro de testes manuais.
- Relatório com comandos executados, resultados, ambientes testados, métricas e pendências reais.
- Lista de limitações da v1: relay obrigatório, consumo de banda por espectador, estado efêmero e clientes ainda não homologados.

**24. Definição de pronto e decisões que não podem ficar implícitas**

A implementação local está pronta quando builds e testes relevantes passam, há código real para todos os fluxos da v1, configuração reproduzível e nenhuma credencial embutida. A integração está homologada quando imagem, som, autorização, reconexão e moderação foram testados no Discord real pelo proxy, com evidência.

O relatório final precisa separar essas duas condições. Uma implantação ou homologação pendente por falta de acesso externo não deve ser ocultada, nem impedir a entrega do código local já verificável.

Decisões fechadas por este plano: captura no app nativo; Activity como espectador; WSS/relé; serviço de domínio fixo; uma conexão upstream por espectador; credencial restrita sem compartilhar `k`; identidade validada por OAuth e API de instância; moderação nativa preservada; nenhuma dependência de GStreamer no serviço; processo único e estado efêmero na v1.

Decisões configuráveis: domínio/provedor, limites de banda/espectadores, timeouts, detalhes visuais e layout exato de módulos. Alterações arquiteturais maiores devem ser justificadas com evidência e registradas em uma decisão técnica antes de reescrever partes substanciais.

Uma evolução futura pode substituir os túneis por um transporte de saída nativo que publique diretamente no serviço e compartilhe uma cópia por camada entre espectadores. Isso exige outro protocolo/controle de assinaturas e não deve ser apresentado como funcionalidade já entregue pela ponte individual da v1.

**25. Referências para a implementação**

Revalidar documentação e versões na data da codificação. As rotas do próprio Telinha propostas neste plano não são rotas do Discord.

| Assunto | Fonte primária |
|---|---|
| Proxy, WebSocket e ausência de WebRTC | [Networking](https://docs.discord.com/developers/activities/development-guides/networking) |
| Inicialização e autenticação do SDK | [How Activities Work](https://docs.discord.com/developers/activities/how-activities-work) |
| Portal, URL Mapping e abertura da Activity | [Building an Activity](https://docs.discord.com/developers/activities/building-an-activity) |
| Instâncias e autorização pelo backend | [Multiplayer Experience](https://docs.discord.com/developers/activities/development-guides/multiplayer-experience) |
| Campos da instância e usuários presentes | [Application Resource](https://docs.discord.com/developers/resources/application#get-application-activity-instance) |
| Ambiente de teste com proxy | [Local Development](https://docs.discord.com/developers/activities/development-guides/local-development) |
| Acesso de testadores | [Discover and Play My Activity](https://support-dev.discord.com/hc/en-us/articles/21204493235991-How-Can-Users-Discover-and-Play-My-Activity) |

**26. Orientação final ao Claude**

Comece lendo este documento e os arquivos citados. Inspecione o estado real do projeto, apresente brevemente a sequência de execução e implemente por etapas. Use este documento como especificação, não como prova de que as APIs novas já existem. Priorize uma transmissão sintética funcionando no Discord real, depois autenticação, associação e integração completa. Mantenha atualizados os contratos e o relatório de validação conforme descobrir diferenças entre a especificação e o ambiente.

Se houver bloqueio de acesso ao Developer Portal, entregue tudo que puder ser implementado e verificado localmente e indique o passo manual exato restante. Não marque reprodução real no Discord como validada por mocks, screenshots de layout ou testes de navegador fora do proxy.
