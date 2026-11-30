# Instalar e compilar (Windows)

| Passo | O que fazer |
| --- | --- |
| 1 | Duplo clique em `instalar.bat` (aceite o pedido de administrador). Instala compilador C++, Python, Qt 5.14.2 e OpenSSL. Pode rodar de novo: pula o que já existe. |
| 2 | Duplo clique em `compilar.bat`. Gera os 3 editores em `work\PZTools-portable`. |

## Sem compilar: baixar o build pronto

`baixar-build.bat` baixa o último pacote portátil que o GitHub Actions gerou (precisa do
[GitHub CLI](https://cli.github.com/) com `gh auth login`). Cada download vai para uma pasta nova
`work\PZTools-portable-<data>-<commit>`; nada existente é apagado. As pastas configuradas
(Tiles, config, jogo) são copiadas de `work\PZTools-portable\settings\PZTools.ini` quando existem.

| Opção | Efeito |
| --- | --- |
| `-Branch ia-api` | Branch do build (padrão `ia-api`) |
| `-RunId <id>` | Um build específico em vez do último |
| `-Repo dono/nome` | Outro repositório (padrão: o `origin` deste checkout) |
| `-Out <pasta>` | Onde criar a pasta (padrão `work`) |

## Opções do compilar

| Opção | Efeito |
| --- | --- |
| `-Only tilezed` | Só TileZed + BuildingEd |
| `-Only worlded` | Só WorldEd |
| `-ForceQmake` | Roda o `qmake` mesmo sem mudança nos `.pro`/`.pri` (por padrão ele é pulado e só o `nmake` roda) |
| `-NoPackage` | Não monta o pacote portátil |
| `-Tiles "<pasta>"` | Pasta Tiles (com `2x\`) gravada no pacote |
| `-Out "<pasta>"` | Pasta de saída (padrão `work`) |

O pacote portátil só é montado quando os dois projetos já foram compilados ao menos uma vez.

## Conferir o ambiente

`python -m pzed doctor` (em `tools\pzed`) mostra numa tabela a pasta Tiles (2x/1x), a pasta de
config, a pasta do jogo, o token, as portas 47801-47803, a versão do protocolo e os tilesheets que
faltam, cada linha com o que fazer.
