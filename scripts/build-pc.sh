#!/usr/bin/env bash
# Compila o programa do PC (BaseGamerHost.exe) e o instalador.
# Funciona no Linux e no Windows (Git Bash), sem Visual Studio: usa o Zig (pip install ziglang) e o NSIS.
#
#   scripts/build-pc.sh            -> exe + "Instalar Base Gamer X.exe" (desinstalador gerado pelo NSIS)
#   scripts/build-pc.sh exe        -> só o BaseGamerHost.exe
#   scripts/build-pc.sh uninst     -> só o "Desinstalar Base Gamer.exe" (precisa do Windows para rodar o gerador)
#   scripts/build-pc.sh installer  -> instalador usando o exe e o desinstalador já prontos (ex.: assinados)
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT="$PWD"
STEP="${1:-all}"
PY="${PYTHON:-python3}"
command -v "$PY" >/dev/null 2>&1 || PY=python
ZIG="$PY -m ziglang"
OBJ="$ROOT/build/obj"
mkdir -p "$OBJ"

build_exe() {
    cd "$ROOT/host/src"
    local flags=(-target x86_64-windows-gnu -std=c++20 -O2 -I. -I../third_party/amf/include
        -I../third_party/vigemclient/include -I../third_party/qrcodegen
        -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -w)
    # Só no Linux: corrige nomes de cabeçalhos com maiúsculas (no Windows os nomes não diferenciam e a
    # correção faria o cabeçalho incluir a si mesmo).
    case "$(uname -s)" in
        MINGW*|MSYS*|CYGWIN*) ;;
        *) flags+=(-I../third_party/shim) ;;
    esac
    for f in *.cpp ../third_party/qrcodegen/*.cpp ../third_party/vigemclient/src/*.cpp; do
        [ -f "$f" ] || continue
        echo "compilando $f"
        $ZIG c++ "${flags[@]}" -c "$f" -o "$OBJ/$(basename "${f%.cpp}").o"
    done
    cd "$ROOT/host/res"
    # "-fo" (não "/fo"): no Git Bash do Windows, "/fo" vira um caminho de pasta.
    $ZIG rc -fo "$OBJ/basegamer.res" basegamer.rc
    $ZIG c++ -target x86_64-windows-gnu -O2 "$OBJ"/*.o "$OBJ/basegamer.res" -o "$ROOT/build/BaseGamerHost.exe" \
        -Wl,--subsystem,windows -ld3d11 -ldxgi -lws2_32 -liphlpapi -lwinmm -lole32 -loleaut32 -lsetupapi -lshell32 \
        -luser32 -lgdi32 -ladvapi32 -lbcrypt -lwinhttp -lcomdlg32 -lversion -lwindowscodecs -luuid -lmfplat \
        -lcrypt32 -ldwmapi -luxtheme -lqwave -lpowrprof -static
    echo "pronto: build/BaseGamerHost.exe"
}

build_uninst() {
    cd "$ROOT/instalador"
    cp -f "$ROOT/build/BaseGamerHost.exe" .  # o NSIS confere os arquivos mesmo só gerando o desinstalador
    makensis -V2 -DINNER BaseGamer.nsi
    ./gera-desinstalador.exe
    mv -f "Desinstalar Base Gamer.exe" "$ROOT/build/"
    rm -f gera-desinstalador.exe
    echo "pronto: build/Desinstalar Base Gamer.exe"
}

build_installer() {
    cd "$ROOT/instalador"
    cp -f "$ROOT/build/BaseGamerHost.exe" .
    if [ -f "$ROOT/build/Desinstalar Base Gamer.exe" ]; then
        cp -f "$ROOT/build/Desinstalar Base Gamer.exe" .
        makensis -V2 -DPREBUILT_UNINST BaseGamer.nsi
        rm -f "Desinstalar Base Gamer.exe"
    else
        makensis -V2 BaseGamer.nsi
    fi
    local ver
    ver=$(sed -n 's/^!define VERSION "\(.*\)"/\1/p' BaseGamer.nsi)
    mv -f "Instalar Base Gamer $ver.exe" "$ROOT/build/"
    echo "pronto: build/Instalar Base Gamer $ver.exe"
}

case "$STEP" in
    exe) build_exe ;;
    uninst) build_uninst ;;
    installer) build_installer ;;
    all) build_exe; build_installer ;;
    *) echo "uso: $0 [all|exe|uninst|installer]"; exit 1 ;;
esac
