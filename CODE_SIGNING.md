# Code signing policy

> **Status:** applying to the [SignPath Foundation](https://signpath.org) open
> source program. Until it is approved, Windows release files are **not**
> Authenticode-signed (Windows may show a SmartScreen warning).
>
> Once approved: *Free code signing provided by
> [SignPath.io](https://signpath.io), certificate by
> [SignPath Foundation](https://signpath.org).*

*Resumo em português no fim.*

## Scope

Signed artifacts (Windows):

- `Colae.exe` — the program;
- `Instalar-Colae-<version>.exe` — the installer.

Bundled third-party binaries (`ffmpeg.exe`, the official static build from
[gyan.dev](https://www.gyan.dev/ffmpeg/builds/), pinned by version and SHA-256
in the build workflow) are **not** signed with the project certificate. See
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Build

Every push is built by GitHub Actions on GitHub-hosted runners, from the
public source in this repository, by the workflow
[`.github/workflows/compilar.yml`](.github/workflows/compilar.yml). Signed
releases will be made **only** from files produced by that workflow, never
from a personal machine.

## Team and roles

| Role | Members |
|---|---|
| Committers and reviewers | [Nikao1](https://github.com/Nikao1) |
| Approvers | [Nikao1](https://github.com/Nikao1) |

All members use multi-factor authentication on GitHub and SignPath. Every
signing request is manually approved.

## Privacy

Colaê does not collect telemetry or analytics. It only talks to other systems
for what the user asks it to do, as described in [PRIVACIDADE.md](PRIVACIDADE.md):

- **Signaling server** (default `https://colae.onrender.com`, or one the user
  configures): used when the user creates or joins a room, to introduce the
  participants. It sees the short room code and IP addresses. Names, chat,
  photos and previews are end-to-end encrypted with a key the server never
  receives.
- **Other participants** in the room: screen, audio and voice go directly
  between them (peer-to-peer), encrypted.
- **Update check**: on start and every 6 hours the program asks the configured
  signaling server for the latest version number. It can be turned off in
  Settings → General → "Procurar atualizações sozinho". Updates are only
  downloaded (from this repository's GitHub Releases) when the user clicks
  "Atualizar", and are only installed if the author's update signature
  verifies.

## Resumo (pt-BR)

O Colaê está se inscrevendo no programa de assinatura gratuita para código
aberto da SignPath Foundation. Os arquivos oficiais são compilados pelo GitHub
Actions a partir deste repositório público, e cada assinatura é aprovada
manualmente pelo autor. O programa não coleta telemetria: ele só se conecta ao
servidor de sinalização (para entrar nas salas e ver se há versão nova, o que
pode ser desligado), às pessoas da sala (direto, criptografado) e ao GitHub
quando você clica em "Atualizar". Detalhes em [PRIVACIDADE.md](PRIVACIDADE.md).
