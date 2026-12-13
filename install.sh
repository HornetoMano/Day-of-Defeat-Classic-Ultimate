#!/usr/bin/env bash
# Day of Defeat Classic Ultimate - instalador (Linux)
# Copia o pacote do mod para a sua instalação existente do Day of
# Defeat (Steam). O liblist.gam original é preservado como backup em
# liblist.gam.orig.bak e um ranks.dat existente (seus níveis salvos)
# nunca é sobrescrito.
set -euo pipefail

SRC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PAYLOAD="$SRC_DIR/dod"

localizar_dod() {
    if [[ -n "${DOD_DIR:-}" && -d "$DOD_DIR" ]]; then
        echo "$DOD_DIR"
        return
    fi
    local cand
    # Locais comuns do Steam (incl. bibliotecas em HDs externos)
    while IFS= read -r cand; do
        if [[ -f "$cand/liblist.gam" ]]; then
            echo "$cand"
            return
        fi
    done < <(find "$HOME/.local/share/Steam" /run/media/"$USER" -maxdepth 7 -type d -path "*steamapps/common/Half-Life/dod" 2>/dev/null | sort -u)
    return 1
}

DOD_DIR="$(localizar_dod || true)"
if [[ -z "${DOD_DIR:-}" || ! -f "$DOD_DIR/liblist.gam" ]]; then
    echo "erro: pasta do Day of Defeat não encontrada." >&2
    echo "Instale o Day of Defeat pelo Steam (app 30) ou rode com:" >&2
    echo "  DOD_DIR=/caminho/para/Half-Life/dod $0" >&2
    exit 1
fi

echo "Instalando o Day of Defeat Classic Ultimate em: $DOD_DIR"

# 1) Backup do liblist.gam original (uma única vez).
if [[ ! -f "$DOD_DIR/liblist.gam.orig.bak" ]]; then
    cp "$DOD_DIR/liblist.gam" "$DOD_DIR/liblist.gam.orig.bak"
    echo "backup: liblist.gam -> liblist.gam.orig.bak"
fi

# 2) Copia o pacote (addons, bots e binds do usuário).
cp -r "$PAYLOAD/addons" "$DOD_DIR/"
cp -r "$PAYLOAD/new_bot" "$DOD_DIR/"
cp "$PAYLOAD/userconfig.cfg" "$DOD_DIR/userconfig.cfg"
chmod +x "$DOD_DIR"/addons/metamod/dlls/*.so "$DOD_DIR"/new_bot/*.so 2>/dev/null || true

# 3) Aponta o jogo para o MetaMod (só a linha do Linux).
sed -i 's|^gamedll_linux "dlls/dod.so"|gamedll_linux "addons/metamod/dlls/metamod.so"|' "$DOD_DIR/liblist.gam"

echo
echo "Pronto! Reinicie o Steam/jogo, crie um servidor e jogue:"
echo "  Numpad 1 = menu de bots | 2/3 = rank/top | 6 = placar do modo"
echo "  Numpad 7 = Team Deathmatch | 8 = Free For All | 9 = Normal"
echo "Instruções completas em dod/addons/metamod/LEIA-ME_mods.txt"
