# Como Adicionar Idiomas Não-Romanos (Cirílico, CJK, Árabe, etc.)

Esta pasta (`locales/`) contém oficialmente os **6 idiomas de alfabeto latino/romano** suportados nativamente pelas fontes TrueType originais de *Hitman 2: Silent Assassin*:

- `en.json` — English (Original)
- `pt.json` — Português
- `es.json` — Español
- `fr.json` — Français
- `de.json` — Deutsch
- `it.json` — Italiano

---

## Por que idiomas não-romanos (Russo, Chinês, Japonês, Coreano, etc.) não vêm habilitados por padrão?

A engine **Glacier 1** usa **FreeType** para rasterizar os glifos em um atlas de textura a partir dos arquivos `.TTF` empacotados dentro de `game_files/` e da lista `AllLevels/ExtraCharacters/ExtraCharacters` presente nos arquivos `.LOC`.

1. **Cobertura das fontes originais:** As fontes `.TTF` originais da edição ocidental de `game_files/` contêm apenas glifos ASCII e *Extended Latin* (acentuação de PT, ES, FR, DE, IT). Glifos cirílicos (`U+0400–U+04FF`), CJK (`U+3000–U+9FFF`), Hangul ou Árabe não existem nessas fontes originais e aparecem em branco ou como quadrados caso não haja substituição de fonte.
2. **Tamanho do atlas CJK:** Idiomas ideográficos (Chinês/Japonês) possuem milhares de caracteres únicos, podendo exceder o limite do atlas de fonte pré-alocado pela Glacier 1 se todos os glifos forem injetados de uma vez em `ExtraCharacters`.

---

## Passo a passo para adicionar um idioma não-romano

O sistema de localização (`src/i18n/hm2_i18n.c`) **já é 100% UTF-8** e extrai automaticamente todos os codepoints Unicode BMP (`U+0080–U+FFFF`) do catálogo ativo para injetá-los em `AllLevels/ExtraCharacters/ExtraCharacters`. Para adicionar suporte completo a um idioma não-romano (ex.: Russo `ru`, Japonês `ja` ou Chinês `zh`), siga os 4 passos abaixo:

### 1. Criar o catálogo UTF-8 em `locales/<codigo>.json`
- Copie `locales/pt.json` (que contém todas as 2.307 chaves do jogo) para `locales/<codigo>.json` (ex.: `locales/ru.json`).
- Salve o arquivo em **UTF-8** (sem BOM ou com BOM UTF-8; ambos são aceitos pelo parser em `src/i18n/hm2_i18n.c`).
- Preserve intactas todas as variáveis da engine (ex.: `$Briefing`, `$Map`, `$Crouch`, `$IS_OpenSelection`, `\n`).

### 2. Fornecer uma fonte TrueType (`.ttf`) com cobertura do alfabeto desejado via Mod VFS
- **Nunca modifique `game_files/` diretamente.**
- Crie um mod em `mods/font_<codigo>/` contendo uma fonte `.ttf` livre (ex.: *Noto Sans*, *Noto Sans CJK*, *DejaVu Sans*, *PT Sans*) com os mesmos nomes de arquivo de fonte esperados pelo jogo dentro do VFS (`mods/font_<codigo>/...`), ativando o mod no `hm2_launcher.exe` ou em `user_data/hm2_config.ini`.
- Para idiomas **CJK** (Chinês/Japonês/Coreano), prefira fontes compactas ou implemente um *hook* de paginação/atlas dinâmico no rasterizador de texto caso a quantidade de glifos únicos ultrapasse o limite de textura da Glacier 1.
- Para idiomas **RTL** (Árabe/Hebraico), além da fonte `.ttf`, será necessário aplicar *shaping* (ligaduras) e inversão visual *BiDi* ao gerar o JSON ou no patcher `.LOC`.

### 3. Registrar o código do idioma no código-fonte C11
1. Em `include/hm2/hm2_types.h`, adicione o novo valor ao enum `Hm2LangId` e incremente `HM2_LANG_COUNT`:
   ```c
   HM2_LANG_RU = 6, /* Русский */
   HM2_LANG_COUNT = 7
   ```
2. Em `src/common/hm2_config.c`, adicione o código ISO (ex.: `"ru"`) em `hm2_lang_code()` e o nome nativo em UTF-8 em `hm2_lang_native_name()`.
   - O `hm2_launcher.exe` (menu suspenso de idiomas), a tecla `F8` (*hot-swap* em jogo) e o `hm2_i18n.c` passam a reconhecer o novo idioma automaticamente via `HM2_LANG_COUNT`.

### 4. Recompilar e validar
- Execute `.\build.ps1` na raiz do projeto.
- Selecione o idioma no `hm2_launcher.exe` (ou configure `language = <codigo>` em `user_data/hm2_config.ini`) e valide menus, briefings, objetivos e legendas in-game.
