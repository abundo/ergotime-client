#!/usr/bin/env bash
# Cross-compile a static Linux aarch64 binary from x86_64 inside podman or docker.
#
# The image holds gcc-aarch64-linux-gnu and an aarch64 Fedora sysroot. Qt for
# aarch64 is built from the same 6.12.1 qtbase sources as the x86_64 static kit.
# Host moc/rcc/uic come from $QT_ROOT/static/$QT_VERSION (or the desktop kit).
#
#   ./scripts/container-build-linux-aarch64.sh            # Qt + binary
#   ./scripts/container-build-linux-aarch64.sh install-qt
#   ./scripts/container-build-linux-aarch64.sh build
#
# Output: build/ergotime-linux-aarch64
# Qt prefix: $QT_ROOT/static/$QT_VERSION-aarch64

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ACTION="${1:-all}"
QT_VERSION="${QT_VERSION:-6.12.1}"
QT_ROOT="${QT_ROOT:-$HOME/Qt}"
DESKTOP_QT="$QT_ROOT/$QT_VERSION/gcc_64"
STATIC_QT="$QT_ROOT/static/$QT_VERSION"
if [[ -z "${QT_HOST_PATH:-}" ]]; then
  if [[ -x "$STATIC_QT/libexec/moc" ]]; then
    QT_HOST_PATH="$STATIC_QT"
  elif [[ -x "$DESKTOP_QT/libexec/moc" ]]; then
    QT_HOST_PATH="$DESKTOP_QT"
  fi
fi
HOST_QT="${QT_HOST_PATH:-}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
IMAGE="${IMAGE:-localhost/ergotime-cpp-linux-aarch64:${QT_VERSION}}"
PREFIX_REL="static/${QT_VERSION}-aarch64"
DOCKERFILE="$ROOT/docker/Dockerfile.linux-aarch64"
TOOLCHAIN="/src/cmake/linux-aarch64.cmake"

detect_engine() {
  if [[ -n "${CONTAINER_ENGINE:-}" ]]; then
    command -v "$CONTAINER_ENGINE" >/dev/null 2>&1 || {
      echo "error: CONTAINER_ENGINE=$CONTAINER_ENGINE not found" >&2
      exit 1
    }
    echo "$CONTAINER_ENGINE"
    return
  fi
  if command -v podman >/dev/null 2>&1; then
    echo podman
    return
  fi
  if command -v docker >/dev/null 2>&1; then
    echo docker
    return
  fi
  echo "error: neither podman nor docker found" >&2
  exit 1
}

ENGINE="$(detect_engine)"
case "$ACTION" in
  all|install-qt|build) ;;
  *)
    echo "error: unknown action '$ACTION' (use: all | install-qt | build)" >&2
    exit 1
    ;;
esac

if [[ ! -x "$HOST_QT/libexec/moc" ]]; then
  echo "error: Linux Qt host tools not found" >&2
  echo "       looked for moc in:" >&2
  echo "         $STATIC_QT/libexec/moc" >&2
  echo "         $DESKTOP_QT/libexec/moc" >&2
  echo "       run 'make static-container' first, or set QT_HOST_PATH" >&2
  exit 1
fi

host_real="$(realpath "$HOST_QT")"
root_real="$(realpath "$QT_ROOT")"
case "$host_real" in
  "$root_real"/*)
    HOST_QT_CONTAINER="/qt/${host_real#"$root_real"/}"
    HOST_MOUNT=()
    ;;
  *)
    HOST_QT_CONTAINER="/qt-host"
    HOST_MOUNT=(-v "$HOST_QT:/qt-host:Z")
    ;;
esac

echo "==> container Linux aarch64 static cross-build"
echo "    engine   : $ENGINE"
echo "    action   : $ACTION"
echo "    Qt       : $QT_VERSION"
echo "    host Qt  : $HOST_QT"
echo "    prefix   : $QT_ROOT/$PREFIX_REL"
echo "    jobs     : $JOBS"

mkdir -p "$QT_ROOT/src" "$QT_ROOT/build" "$QT_ROOT/static" "$ROOT/build"

echo "==> Building aarch64 cross image"
"$ENGINE" build -f "$DOCKERFILE" -t "$IMAGE" "$ROOT/docker"

RUN=(
  --rm
  -i
  -e "QT_VERSION=$QT_VERSION"
  -e "QT_ROOT=/qt"
  -e "QT_HOST_PATH=$HOST_QT_CONTAINER"
  -e "QT_STATIC_PREFIX=/qt/$PREFIX_REL"
  -e "QT_BUILD=/qt/build/qtbase-static-${QT_VERSION}-aarch64"
  -e "JOBS=$JOBS"
  -e "HOME=/tmp/home"
  -e "ACTION=$ACTION"
  -e "ERGOTIME_RELEASE=${ERGOTIME_RELEASE:-}"
  -e "LANG=C.UTF-8"
  -e "LC_ALL=C.UTF-8"
  -e "PKG_CONFIG_SYSROOT_DIR=/sysroot"
  -e "PKG_CONFIG_LIBDIR=/sysroot/usr/lib64/pkgconfig:/sysroot/usr/share/pkgconfig"
  -v "$ROOT:/src:Z"
  -v "$QT_ROOT:/qt:Z"
  -w /src
)
RUN+=("${HOST_MOUNT[@]}")
if [[ "$ENGINE" == "podman" ]]; then
  RUN+=(--userns=keep-id --security-opt label=disable)
else
  RUN+=(--user "$(id -u):$(id -g)")
fi

echo "==> Running in container"
"$ENGINE" run "${RUN[@]}" "$IMAGE" bash -s <<'EOS'
set -euo pipefail
mkdir -p "$HOME"
export PATH="/usr/bin:$PATH"
export PKG_CONFIG_SYSROOT_DIR=/sysroot
export PKG_CONFIG_LIBDIR=/sysroot/usr/lib64/pkgconfig:/sysroot/usr/share/pkgconfig

install_qt() {
  if [[ -f "$QT_STATIC_PREFIX/lib/libQt6Core.a" || -f "$QT_STATIC_PREFIX/lib64/libQt6Core.a" ]] &&
     [[ -f "$QT_STATIC_PREFIX/plugins/sqldrivers/libqsqlite.a" ]] &&
     [[ -f "$QT_STATIC_PREFIX/plugins/platforms/libqxcb.a" ]] &&
     [[ -f "$QT_STATIC_PREFIX/plugins/platforms/libqwayland.a" ]]; then
    echo "==> aarch64 static Qt already at $QT_STATIC_PREFIX"
    return
  fi
  src="$QT_ROOT/src/qtbase-everywhere-src-$QT_VERSION"
  tarball="$QT_ROOT/src/qtbase-everywhere-src-$QT_VERSION.tar.xz"
  url="https://download.qt.io/official_releases/qt/${QT_VERSION%.*}/$QT_VERSION/submodules/qtbase-everywhere-src-$QT_VERSION.tar.xz"
  if [[ ! -d "$src" ]]; then
    if [[ ! -f "$tarball" ]]; then
      echo "==> Downloading $url"
      curl -fL --retry 3 -o "$tarball.partial" "$url"
      mv "$tarball.partial" "$tarball"
    fi
    tar -C "$QT_ROOT/src" -xf "$tarball"
  fi
  build="$QT_BUILD"
  mkdir -p "$build"
  if [[ ! -f "$build/build.ninja" ]]; then
    echo "==> Configuring static Qt for Linux aarch64"
    cmake -G Ninja -S "$src" -B "$build" \
    -DCMAKE_TOOLCHAIN_FILE=/src/cmake/linux-aarch64.cmake \
    -DCMAKE_INSTALL_PREFIX="$QT_STATIC_PREFIX" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DQT_HOST_PATH="$QT_HOST_PATH" \
    -DBUILD_SHARED_LIBS=OFF \
    -DQT_BUILD_EXAMPLES=OFF \
    -DQT_BUILD_TESTS=OFF \
    -DFEATURE_widgets=ON \
    -DFEATURE_sql=ON \
    -DFEATURE_sql_sqlite=ON \
    -DFEATURE_system_sqlite=OFF \
    -DFEATURE_testlib=OFF \
    -DFEATURE_network=ON \
    -DFEATURE_dbus=ON \
    -DFEATURE_icu=OFF \
    -DFEATURE_openssl=ON \
    -DFEATURE_opengl=ON \
    -DFEATURE_xcb=ON \
    -DFEATURE_wayland=ON \
    -DFEATURE_waylandscanner=ON \
    -DFEATURE_qtwaylandscanner=ON \
    -DFEATURE_wayland_client=ON \
    -DFEATURE_wayland_egl=ON \
    -DFEATURE_wayland_client_xdg_shell=ON \
    -DINPUT_opengl=desktop
  else
    echo "==> Resuming static Qt for Linux aarch64"
  fi
  cmake --build "$build" --parallel "$JOBS"
  cmake --install "$build"
  if [[ -d "$QT_STATIC_PREFIX/lib64" && ! -d "$QT_STATIC_PREFIX/lib" ]]; then
    ln -sfn lib64 "$QT_STATIC_PREFIX/lib"
  fi
}

case "${ACTION}" in
  install-qt|all) install_qt ;;
esac
case "${ACTION}" in
  build|all)
    cmake -S /src -B /src/build-aarch64 \
      -DCMAKE_TOOLCHAIN_FILE=/src/cmake/linux-aarch64.cmake \
      -DCMAKE_BUILD_TYPE=Release \
      -DERGOTIME_STATIC=ON \
      -DQT_STATIC_PREFIX="$QT_STATIC_PREFIX" \
      -DQT_HOST_PATH="$QT_HOST_PATH"
    cmake --build /src/build-aarch64 --parallel "$JOBS"
    mkdir -p /src/build
    cp -f /src/build-aarch64/ergotime /src/build/ergotime-linux-aarch64
    file /src/build/ergotime-linux-aarch64
    ;;
esac
EOS

echo "==> Done"
echo "    static Qt: $QT_ROOT/$PREFIX_REL"
echo "    binary   : $ROOT/build/ergotime-linux-aarch64"
