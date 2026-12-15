#!/usr/bin/env bash
set -euo pipefail

# Architectures to build. Add/remove as needed.
# Common Linux targets: linux/amd64, linux/arm64, linux/arm/v7, linux/386, linux/ppc64le, linux/s390x, linux/riscv64
PLATFORMS=(linux/amd64 linux/arm64)

OUT_DIR="${OUT_DIR:-dist}"
IMAGE_TAG="${IMAGE_TAG:-catg-build}"
BUILDER_NAME="${BUILDER_NAME:-catg-builder}"

# --- prerequisites -----------------------------------------------------------

command -v docker >/dev/null || { echo "docker not found in PATH" >&2; exit 1; }

if ! docker buildx version >/dev/null 2>&1; then
    echo "docker buildx not available. Install Docker Desktop or the buildx plugin." >&2
    exit 1
fi

# Register QEMU handlers for foreign-arch emulation. Idempotent.
echo ">> Registering QEMU binfmt handlers..."
docker run --privileged --rm tonistiigi/binfmt --install all >/dev/null

# Create (or reuse) a buildx builder with multi-platform support.
if ! docker buildx inspect "$BUILDER_NAME" >/dev/null 2>&1; then
    echo ">> Creating buildx builder '$BUILDER_NAME'..."
    docker buildx create --name "$BUILDER_NAME" --driver docker-container --use >/dev/null
else
    docker buildx use "$BUILDER_NAME"
fi
docker buildx inspect --bootstrap >/dev/null

# --- build -------------------------------------------------------------------

mkdir -p "$OUT_DIR"

for platform in "${PLATFORMS[@]}"; do
    arch="${platform##*/}"          # e.g. amd64, arm64, v7
    # normalize "arm/v7" → "armv7"
    arch="${arch/\//}"
    out="$OUT_DIR/catg-linux-$arch"

    echo ""
    echo ">> Building $platform → $out"
    docker buildx build \
        --builder "$BUILDER_NAME" \
        --platform "$platform" \
        --target export \
        --output "type=local,dest=$OUT_DIR/_tmp-$arch" \
        --tag "$IMAGE_TAG:$arch" \
        --progress plain \
        .

    mv "$OUT_DIR/_tmp-$arch/catg" "$out"
    rmdir "$OUT_DIR/_tmp-$arch"
    chmod +x "$out"
done

# --- verify ------------------------------------------------------------------

echo ""
echo ">> Build results:"
for f in "$OUT_DIR"/catg-linux-*; do
    printf '  %s\n    %s\n    size: %s bytes\n' \
        "$f" "$(file -b "$f")" "$(stat -c%s "$f" 2>/dev/null || stat -f%z "$f")"
done

echo ""
echo "Done. Binaries are in $OUT_DIR/"