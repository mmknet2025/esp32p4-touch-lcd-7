#!/usr/bin/env bash
# 将 ESP32-P4 平板三仓全量 git bundle 与现役/归档固件镜像同步备份至绿联 NAS
# 目标：/mnt/nas/nas/nas/linux/esp32p4-backup/
set -euo pipefail

NAS_ROOT="/mnt/nas/nas/nas/linux"
BACKUP_ROOT="$NAS_ROOT/esp32p4-backup"
BUNDLE_DIR="$BACKUP_ROOT/git-bundles"
FW_DST="$BACKUP_ROOT/firmware-archive"

REPO_MAIN="$HOME/workspace/esp32p4-touch-lcd-7"
REPO_BOARD="$REPO_MAIN/upstream/board-repo"
REPO_BRIDGE="$HOME/workspace/hermes-voice-bridge"

if [ ! -d "$NAS_ROOT" ]; then
  echo "FATAL: NAS 目录未挂载或不存在: $NAS_ROOT" >&2
  exit 1
fi

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

# 校验写权限
PROBE_FILE="$NAS_ROOT/.write-probe-$$"
if ! touch "$PROBE_FILE" 2>/dev/null; then
  echo "FATAL: NAS 目录不可写: $NAS_ROOT" >&2
  exit 1
fi
rm -f "$PROBE_FILE"

mkdir -p "$BUNDLE_DIR" "$FW_DST"

declare -A REPOS=(
  ["board-repo"]="$REPO_BOARD"
  ["esp32p4-touch-lcd-7"]="$REPO_MAIN"
  ["hermes-voice-bridge"]="$REPO_BRIDGE"
)

MANIFEST_TMP="$TMP_DIR/MANIFEST.txt"
SUMS_TMP="$TMP_DIR/SHA256SUMS"
TS="$(TZ=Asia/Shanghai date '+%Y-%m-%d %H:%M:%S %Z')"

{
  echo "# ESP32-P4 平板三仓全量备份清单 (v0.8.0 主仓: esp32p4-touch-lcd-7/firmware/tablet-os)"
  echo "# 生成时间: $TS"
  echo "# 说明: 仅包含已提交 Git 历史与归档固件，不含 .env / 密钥文件"
  echo ""
} > "$MANIFEST_TMP"
: > "$SUMS_TMP"

for name in board-repo esp32p4-touch-lcd-7 hermes-voice-bridge; do
  repo="${REPOS[$name]}"
  if [ ! -d "$repo/.git" ]; then
    echo "FATAL: Git 仓库不存在: $repo" >&2
    exit 1
  fi
  out_bundle="$TMP_DIR/${name}.bundle"
  echo "=== 生成 bundle: $name ($repo) ==="
  git -C "$repo" bundle create "$out_bundle" --all
  git -C "$repo" bundle verify "$out_bundle"
  sha="$(sha256sum "$out_bundle" | awk '{print $1}')"
  size="$(stat -c %s "$out_bundle")"
  head_line="$(git -C "$repo" log -1 --oneline)"
  branches="$(git -C "$repo" for-each-ref --format='  %(refname:short) -> %(objectname:short)' refs/heads/ refs/tags/)"

  cp -f "$out_bundle" "$BUNDLE_DIR/${name}.bundle.tmp"
  mv -f "$BUNDLE_DIR/${name}.bundle.tmp" "$BUNDLE_DIR/${name}.bundle"
  echo "${sha}  ${name}.bundle" >> "$SUMS_TMP"

  {
    echo "## $name"
    echo "- 源路径: $repo"
    echo "- 文件: git-bundles/${name}.bundle (${size} bytes)"
    echo "- SHA256: $sha"
    echo "- HEAD: $head_line"
    echo "- 恢复命令: git clone /mnt/nas/nas/nas/linux/esp32p4-backup/git-bundles/${name}.bundle ${name}"
    echo "- Refs:"
    echo "$branches"
    echo ""
  } >> "$MANIFEST_TMP"
done

cp -f "$SUMS_TMP" "$BUNDLE_DIR/SHA256SUMS"
cp -f "$MANIFEST_TMP" "$BACKUP_ROOT/MANIFEST.txt"

echo "=== 同步固件归档到 NAS ==="
FW_SRC_ARCHIVE="$HOME/workspace/firmware-archive"
if [ -d "$FW_SRC_ARCHIVE" ]; then
  while IFS= read -r src_dir; do
    [ -d "$src_dir" ] || continue
    dir="$(basename "$src_dir")"
    mkdir -p "$FW_DST/$dir"
    cp -rf "$src_dir/." "$FW_DST/$dir/"
    echo "Synced firmware archive: $dir"
  done < <(ls -1dt "$FW_SRC_ARCHIVE"/esp32-p4-* 2>/dev/null | head -n 3)
fi
if [ -d "$HOME/workspace/cp-firmware-3.1.0" ]; then
  mkdir -p "$FW_DST/cp-firmware-3.1.0"
  cp -rf "$HOME/workspace/cp-firmware-3.1.0/." "$FW_DST/cp-firmware-3.1.0/"
  echo "Synced firmware archive: cp-firmware-3.1.0"
fi

echo "=== 校验 NAS 上备份可读性与完整性 ==="
(cd "$BUNDLE_DIR" && sha256sum -c SHA256SUMS)
for name in board-repo esp32p4-touch-lcd-7 hermes-voice-bridge; do
  git ls-remote "$BUNDLE_DIR/${name}.bundle" >/dev/null
  echo "OK: git ls-remote ${name}.bundle"
done

echo "=== NAS 备份完成: $BACKUP_ROOT ==="
