#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
work=${BOOTMENU_BUILD_DIR:-"$root/.build"}
mkdir -p "$work" "$root/dist"
work=$(cd "$work" && pwd)

checkout() {
    local url=$1 revision=$2 directory=$3
    if [[ ! -d "$directory/.git" ]]; then
        git init "$directory"
        git -C "$directory" remote add origin "$url"
    fi
    if [[ "$revision" == refs/heads/main ]]; then
        git -C "$directory" fetch --depth=1 origin "$revision"
        revision=$(git -C "$directory" rev-parse FETCH_HEAD)
    elif ! git -C "$directory" cat-file -e "$revision^{commit}" 2>/dev/null; then
        git -C "$directory" fetch --depth=1 origin "$revision"
    fi
    git -C "$directory" checkout --detach --force "$revision"
}

checkout https://github.com/Project-Silicium/Mu-Silicium.git \
    refs/heads/main "$work/Mu-Silicium"
checkout https://github.com/madler/zlib.git \
    51b7f2abdade71cd9bb0e7a373ef2610ec6f9daf "$work/zlib"

cd "$work/Mu-Silicium"
mu_commit=$(git rev-parse HEAD)
echo "Mu-Silicium commit: $mu_commit"
git -c diff.ignoreSubmodules=all submodule sync --recursive
git submodule update --init --recursive --depth 1 --jobs 8
if [[ ${BOOTMENU_USE_CCACHE:-0} == 1 ]]; then
    command -v ccache >/dev/null
    export BOOTMENU_REAL_CLANG
    BOOTMENU_REAL_CLANG=$(command -v clang)
    export BOOTMENU_CCACHE_WRAPPER="$work/ccache-bin/clang"
    mkdir -p "$(dirname "$BOOTMENU_CCACHE_WRAPPER")"
    cat > "$BOOTMENU_CCACHE_WRAPPER" <<'EOF'
#!/usr/bin/env bash
exec ccache "$BOOTMENU_REAL_CLANG" "$@"
EOF
    chmod +x "$BOOTMENU_CCACHE_WRAPPER"
fi
python3 "$root/prepare.py" "$PWD" "$work/zlib"

python3 -m venv "$work/venv"
source "$work/venv/bin/activate"
python -m pip install -r pip-requirements.txt
export CLANGPDB_AARCH64_PREFIX=aarch64-linux-gnu-
# A failed or updated build can leave setup and dependency files out of sync.
if [[ -d Build && ! -f Conf/tools_def.txt ]]; then
    python Platforms/OnePlus/dodgePkg/DeviceBuild.py --update -t RELEASE
fi
python build_uefi.py -d dodge -r RELEASE

mkdir -p "$root/dist/flash"
python "$root/verify-image.py" Mu-dodge.img --flash-output "$root/dist/flash/boot.img"
install -m 644 Mu-dodge.img "$root/dist/boot.img"
(cd "$root/dist" && sha256sum boot.img > boot.img.sha256)
printf "%s\n" "$mu_commit" > "$root/dist/Mu-Silicium.commit"
(cd "$root/dist/flash" && sha256sum boot.img > boot.img.sha256)
install -m 644 "$root/dist/Mu-Silicium.commit" "$root/dist/flash/Mu-Silicium.commit"
