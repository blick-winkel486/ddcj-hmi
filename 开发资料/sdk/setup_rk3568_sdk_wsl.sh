#!/usr/bin/env bash
# =============================================================================
#  RK3568 (DC-CY568 / rk356x-linux) SDK 编译环境一键搭建  —— WSL Ubuntu 版
# =============================================================================
#  依据: http://wikicn.gzdcsmt.com/wendang_id_38.html 「Linux源码编译与环境搭建」
#
#  在 WSL Ubuntu 里、以【普通用户】执行（不要用 root）：
#      bash /mnt/d/it/实习/电卫士/开发资料/sdk/setup_rk3568_sdk_wsl.sh
#
#  可选参数:
#      --skip-apt      跳过 apt 依赖安装（已装过时加快重跑）
#      --no-debian     不放置 Debian rootfs（只搭 SDK）
#      --workdir DIR   指定 SDK 工作目录（默认 ~/proj/rk356x-linux）
#      --sdk   FILE    指定 rk356x-linux-*.tgz 路径
#      --deb   FILE    指定 debain11-*.tgz 路径
#
#  ---------------------------------------------------------------------------
#  ★ 为什么必须解到 WSL 原生 ext4、绝对不能放 /mnt/d —— 实测结论：
#      1) 源码含 460 个软链接：NTFS 上 build.sh/Makefile/rkflash.sh 会退化成
#         "内容为目标路径的普通文件"，编译必错；
#      2) 含 3 个 Windows 保留设备名，git 报 error: invalid path 拒绝写出：
#           kernel/drivers/gpu/drm/nouveau/nvkm/subdev/i2c/aux.c
#           kernel/drivers/gpu/drm/nouveau/nvkm/subdev/i2c/aux.h
#           kernel/include/soc/arc/aux.h
#      3) 含 2 条 254/256 字符超长路径（external/security/rk_tee_user/...），
#         超出 Windows MAX_PATH(260)，报 Filename too long。
#    任一命中都会让 git reset --hard 以 exit 128 失败。
#
#  ★ 关于 Ubuntu 24.04 (noble) 的依赖差异 —— 本脚本的处理策略：
#     不去赌包名清单是否正确，而是「逐个安装 + 装完校验二进制是否存在」。
#     装不上的包只对 GRAPHICAL/辅助功能有影响，判定依据右模"`需要 gnomevfs`"：
#       - python2                   : noble 已移除。RK SDK 用 python3，
#                                    且 python-is-python3 已把 python→python3，不需要；
#       - libgucharmap-2-90-dev     : GNOME 字符表开发库，与编译无关，不需要；
#       - cpp-aarch64-linux-gnu     : 不需要 —— SDK 自带 ARM GCC 10.3
#                                    (prebuilts/gcc/linux-x86/aarch64/...)，
#                                    目标代码不靠系统编译器，也就没有 gcc-13 旧内核风险。
#     真正不能错的（脚本结束后会逐一校验可执行性）：
#       python3 / python / git / make / gcc / g++ / bc / dtc / bison / flex
#       openssl / lz4 / patch / cpio / unzip / rsync / cmake / tar
# =============================================================================
set -uo pipefail

# ---------- 默认路径（含中文，脚本内已做容错定位） -------------------------
SDK_TGZ_DEFAULT="/mnt/d/it/实习/电卫士/开发资料/sdk/01-SDK/rk356x-linux-20260613.tgz"
DEB_TGZ_DEFAULT="/mnt/d/it/实习/电卫士/开发资料/sdk/01-SDK/debian11/debain11-20250809.tgz"
WORKDIR_DEFAULT="$HOME/proj/rk356x-linux"

SDK_TGZ="$SDK_TGZ_DEFAULT"; DEB_TGZ="$DEB_TGZ_DEFAULT"; WORKDIR="$WORKDIR_DEFAULT"
SKIP_APT=0; DO_DEBIAN=1

while [ $# -gt 0 ]; do
  case "$1" in
    --skip-apt)  SKIP_APT=1 ;;
    --no-debian) DO_DEBIAN=0 ;;
    --workdir)   WORKDIR="${2:?--workdir 需要参数}"; shift ;;
    --sdk)       SDK_TGZ="${2:?--sdk 需要参数}"; shift ;;
    --deb)       DEB_TGZ="${2:?--deb 需要参数}"; shift ;;
    -h|--help)   sed -n '2,20p' "$0"; exit 0 ;;
    *) echo "未知参数: $1（用 -h 看帮助）"; exit 1 ;;
  esac
  shift
done

C_OK="\033[32m"; C_WARN="\033[33m"; C_ERR="\033[31m"; C_H="\033[36m"; C_0="\033[0m"
step(){ printf "\n${C_H}==> [%s] %s${C_0}\n" "$1" "$2"; }
ok()  { printf "${C_OK}    ✔ %s${C_0}\n" "$1"; }
warn(){ printf "${C_WARN}    ⚠ %s${C_0}\n" "$1"; }
die() { printf "${C_ERR}    ✘ %s${C_0}\n" "$1"; exit 1; }
export LANG=C.UTF-8 LC_ALL=C.UTF-8

printf "${C_H}
=====================================================================
 RK3568 SDK 编译环境搭建 (WSL Ubuntu)
   SDK 包 : %s
   Debian : %s
   工作目录: %s   <-- 必须在 WSL 原生 ext4 上
=====================================================================${C_0}\n" \
  "$SDK_TGZ" "$DEB_TGZ" "$WORKDIR"

# =============================================================================
step "0/8" "前置检查"
# =============================================================================
[ "$(id -u)" -eq 0 ] && die "不要用 root 运行（教程明确要求）。请退出 sudo 后以普通用户执行。"
[ -d /mnt/d ] || warn "未看到 /mnt/d，若你的盘符不是 D 盘，请用 --sdk/--deb 显式指定。"

# 硬性 guard：工作目录绝不允许落在 /mnt/* 或含中文
case "$WORKDIR" in
  /mnt/*) die "工作目录 '$WORKDIR' 位于 /mnt/ 下的 Windows 文件系统，源码无法在此还原。\n    请改用 WSL 原生目录，例如: --workdir \$HOME/proj/rk356x-linux" ;;
esac
case "$WORKDIR" in
  *[一-龥]*) die "工作目录含中文字符。请改用纯英文路径。" ;;
esac

# 定位 SDK 包（默认路径含中文，找不到就搜）
if [ ! -f "$SDK_TGZ" ]; then
  warn "默认路径找不到 SDK 包，改为在 /mnt/d 下搜索…"
  FOUND=$(find /mnt/d -maxdepth 6 -name 'rk356x-linux-*.tgz' 2>/dev/null | head -1)
  [ -n "$FOUND" ] && { SDK_TGZ="$FOUND"; ok "找到 SDK: $SDK_TGZ"; } || die "未找到 rk356x-linux-*.tgz"
fi
if [ "$DO_DEBIAN" -eq 1 ] && [ ! -f "$DEB_TGZ" ]; then
  FOUND=$(find /mnt/d -maxdepth 6 \( -name 'debain11-*.tgz' -o -name 'debian11-*.tgz' \) 2>/dev/null | head -1)
  [ -n "$FOUND" ] && { DEB_TGZ="$FOUND"; ok "找到 Debian rootfs: $DEB_TGZ"; } || warn "未找到 debian11 rootfs 包，将跳过。"
fi

. /etc/os-release 2>/dev/null || true
printf "    系统: %s %s (%s)\n" "${NAME:-?}" "${VERSION_ID:-?}" "${VERSION_CODENAME:-?}"
[ "${VERSION_ID%%.*}" -ge 18 ] 2>/dev/null || warn "教程建议 Ubuntu 18.04 或更高版本。"

# 磁盘：.git 5.6G + 工作区 13.4G + debian img 4.0G + 产物 ~30G
NEED_GB=55
AVAIL_GB=$(df -BG --output=avail "$HOME" 2>/dev/null | tail -1 | tr -dc '0-9')
printf "    目标盘可用: %s GB / 需要 ≈ %s GB\n" "${AVAIL_GB:-?}" "$NEED_GB"
[ -n "$AVAIL_GB" ] && [ "$AVAIL_GB" -lt "$NEED_GB" ] && \
  die "空间不足：至少需要约 ${NEED_GB}GB。"

SUDO=""
if sudo -n true 2>/dev/null; then SUDO="sudo -n"; elif command -v sudo >/dev/null; then SUDO="sudo"; else die "没有 sudo。"; fi

# =============================================================================
step "1/8" "安装编译依赖"
# =============================================================================
MISSING_LABEL=""
# 逐个尝试一组候选包名（解决不同 Ubuntu 版本包名变化），装上一个就算成功。
# 用法: install_alt "<说明>" <候选包名...>
install_alt(){
  local label="$1"; shift
  local tried=""
  for p in "$@"; do
    tried="$tried $p"
    if $SUDO apt-get install -y --no-install-recommends "$p" >/dev/null 2>&1; then
      return 0
    fi
  done
  MISSING_LABEL="$MISSING_LABEL [$label]$tried"
  return 1
}

if [ "$SKIP_APT" -eq 1 ]; then
  ok "已指定 --skip-apt，跳过安装。"
else
  $SUDO apt-get update -qq || warn "apt-get update 有告警，继续。"

  echo "    —— 基础工具 ——"
  install_alt git        git
  install_alt ssh        ssh
  install_alt make       make
  install_alt gawk       gawk
  install_alt 压缩工具    unzip zip bzip2 gzip xz-utils cpio
  install_alt 文本工具    file patch diffstat rsync sed
  echo "    —— 编译工具链（仅 host 侧，target 侧由 SDK 自带 GCC 10.3 负责）——"
  install_alt 宿主编译器  gcc g++ build-essential
  install_alt libc6-dev  libc6-dev
  install_alt 32位兼容库  gcc-multilib g++-multilib libc6-dev-i386
  install_alt cmake      cmake
  install_alt 自动构建    autoconf automake libtool pkg-config
  echo "    —— 内核/固件构建专用 ——"
  install_alt 设备树编译器 device-tree-compiler
  install_alt bc          bc
  install_alt bison flex  bison flex
  install_alt ncurses     libncurses-dev libncurses5-dev ncurses-dev
  install_alt openssl     libssl-dev
  install_alt lz4         liblz4-tool lz4 liblz4-dev
  install_alt elf处理     patchelf chrpath libelf-dev
  install_alt mkimage相关 u-boot-tools u-boot-tools-any
  echo "    —— python（RK 脚本大量调用 python，必须存在）——"
  install_alt python3    python3
  install_alt python     python-is-python3 python-is-python2
  install_alt pip        python3-pip python3-pip-whl
  echo "    —— 交叉执行 / qemu ——"
  install_alt qemu       qemu-user-static qemu-user-static-binfmt
  install_alt binfmt     binfmt-support
  echo "    —— 其它 ——"
  install_alt expect     expect expect-dev
  install_alt fakeroot   fakeroot
  install_alt texinfo    texinfo
  install_alt gmp/mpc    libgmp-dev libmpc-dev
  install_alt 其它开发库  zlib1g-dev liblz4-dev libudev-dev uuid-dev libfdt-dev
  echo "    ✔ 依赖安装阶段结束（个别缺失会在此步末尾汇总）"

  if [ -n "$MISSING_LABEL" ]; then
    warn "以下包在当前发行版下未能安装（一般不影响编译）:"
    printf "      %s\n" "$MISSING_LABEL"
  else
    ok "全部候选包均可安装。"
  fi
fi

# —— 关键：不看包名，直接校验命令是否存在 ——
MISSBIN=""
need(){ command -v "$1" >/dev/null 2>&1 || MISSBIN="$MISSBIN $1"; }
for b in git make gcc g++ python3 python bc dtc bison flex openssl lz4; do need "$b"; done
for b in patch cpio unzip rsync tar xz gzip file; do need "$b"; done
if [ -n "$MISSBIN" ]; then
  warn "以下关键命令缺失，编译大概率会失败:$MISSBIN"
  echo "      请手动安装后再运行（此时可用 --skip-apt 跳过重复安装）。"
else
  ok "关键命令全部就位: git make gcc g++ python3 python bc dtc bison flex openssl lz4 ..."
fi
python --version 2>&1 | sed 's/^/    python -> /'
dtc --version 2>&1 | head -1 | sed 's/^/    /'

# =============================================================================
step "2/8" "创建工作目录 (WSL 原生 ext4)"
# =============================================================================
if [ -e "$WORKDIR/.git" ]; then
  ok "检测到 $WORKDIR 已有 .git，判定为已解压过，跳过解压。"
  ALREADY=1
else
  ALREADY=0
  mkdir -p "$WORKDIR" || die "无法创建 $WORKDIR"
  ok "已创建 $WORKDIR"
fi
cd "$WORKDIR" || die "无法进入 $WORKDIR"

# =============================================================================
step "3/8" "MD5 校验源码包"
# =============================================================================
SDK_DIR="$(dirname "$SDK_TGZ")"
MD5FILE=""
for cand in "$SDK_DIR/rk356x-linux-20260613.md5" "$SDK_DIR/$(basename "$SDK_TGZ").md5"; do
  [ -f "$cand" ] && { MD5FILE="$cand"; break; }
done
ACTUAL=$(md5sum "$SDK_TGZ" | awk '{print $1}')
EXPECT="d4d4a0a54aa11917a6ad008b57def063"
printf "    实算 : %s\n    期望 : %s\n" "$ACTUAL" "$EXPECT"
if [ "$ACTUAL" = "$EXPECT" ]; then ok "SDK 包 MD5 一致。";
elif [ -n "$MD5FILE" ] && grep -q "$ACTUAL" "$MD5FILE"; then ok "与随包 md5 文件一致。";
else die "MD5 不匹配，源码包可能损坏，请重新下载。"; fi

if [ "$DO_DEBIAN" -eq 1 ] && [ -f "$DEB_TGZ" ]; then
  DACT=$(md5sum "$DEB_TGZ" | awk '{print $1}')
  DEXP="beb0336b41f53a312561fa85ef90db9b"
  printf "    Debian 实算 : %s\n    Debian 期望 : %s\n" "$DACT" "$DEXP"
  [ "$DACT" = "$DEXP" ] && ok "Debian rootfs 包 MD5 一致。" || die "Debian 包 MD5 不匹配，请重新下载。"
fi

# =============================================================================
step "4/8" "解压 SDK (包内只有 .git，属正常)"
# =============================================================================
if [ "$ALREADY" -eq 1 ]; then
  ok "跳过（已解压）。"
else
  echo "    正在解压 5.49 GB …（从 /mnt/d 读取，约 1~3 分钟）"
  tar xzf "$SDK_TGZ" -C "$WORKDIR" || die "解压失败。"
  [ -d "$WORKDIR/.git" ] || die "解压后未见 .git 目录，包结构异常。"
  ok "解压完成（.git 约 5.6 GB）。"
fi

# =============================================================================
step "5/8" "git reset --hard 还原完整源码 (212,001 个文件)"
# =============================================================================
git config --global --add safe.directory "$WORKDIR" 2>/dev/null || true
# 清理可能残留的陈旧锁（上次中断会留下，导致 exit 128）
[ -f "$WORKDIR/.git/index.lock" ] && { warn "发现残留 index.lock，清除…"; rm -f "$WORKDIR/.git/index.lock"; }
HEAD_SHA=$(git -C "$WORKDIR" rev-parse HEAD 2>/dev/null)
[ -n "$HEAD_SHA" ] || die "git 无法读取 HEAD，仓库损坏。"
printf "    HEAD = %s\n" "$HEAD_SHA"

[ "$ALREADY" -eq 0 ] && echo "    正在还原工作区（13.4 GB / 21.2 万文件，约 2~6 分钟）…"
git -C "$WORKDIR" reset --hard >/dev/null 2>&1 \
  || { git -C "$WORKDIR" reset --hard; die "git reset --hard 失败。上面是 git 的原始报错。"; }

TRACKED=$(git -C "$WORKDIR" ls-files | wc -l)
NSYM=$(find "$WORKDIR" -path "$WORKDIR/.git" -prune -o -type l -print | wc -l)
printf "    git 跟踪文件数 : %s（期望 ≈212001）\n    软链接数       : %s（期望 =460）\n" "$TRACKED" "$NSYM"
[ "$TRACKED" -ge 200000 ] || warn "跟踪文件数异常偏低，请检查包完整性。"
[ "$NSYM" -ge 400 ] || warn "软链接数异常偏低。若为 0，说明工作目录不在 ext4（build.sh 会退化成普通文件）。"
for f in build.sh Makefile kernel u-boot rkbin device/rockchip external; do
  [ -e "$WORKDIR/$f" ] || die "缺少关键目录/文件: $f"
done
[ -L "$WORKDIR/build.sh" ] || warn "build.sh 不是软链接（应指向 device/rockchip/common/scripts/build.sh）。"
ok "源码还原完成。"

# =============================================================================
step "6/8" "放置 Debian rootfs (debian/linaro-rootfs.img)"
# =============================================================================
if [ "$DO_DEBIAN" -eq 0 ]; then ok "已指定 --no-debian，跳过。"
elif [ ! -f "$DEB_TGZ" ]; then warn "未指定 Debian 包，跳过。"
else
  mkdir -p "$WORKDIR/debian"
  if [ -f "$WORKDIR/debian/linaro-rootfs.img" ]; then ok "debian/linaro-rootfs.img 已存在，跳过。"
  else
    echo "    正在解压 linaro-rootfs.img (4.03 GB) …"
    tar xzf "$DEB_TGZ" -C "$WORKDIR/debian" || die "Debian rootfs 解压失败。"
    [ -f "$WORKDIR/debian/linaro-rootfs.img" ] || die "解压后未得到 debian/linaro-rootfs.img。"
    ok "已放置 debian/linaro-rootfs.img"
  fi
fi

# =============================================================================
step "7/8" "环境检测（systemd / binfmt / 自带工具链）"
# =============================================================================
# 自带的 ARM GCC 10.3 —— target 侧编译用它，与系统 gcc 版本无关
TC="$WORKDIR/prebuilts/gcc/linux-x86/aarch64"
if ls -d "$TC"/*/bin/aarch64-*-gcc >/dev/null 2>&1; then
  TCBIN=$(ls -d "$TC"/*/bin/aarch64-*-gcc 2>/dev/null | head -1)
  ok "检测到 SDK 自带交叉编译器: ${TCBIN##*/}"
  "$TCBIN" --version 2>/dev/null | head -1 | sed 's/^/      /'
else
  warn "未找到预置交叉编译器（预期在 prebuilts/gcc/linux-x86/aarch64/ 下）。"
fi

# systemd 是否启用
if [ "$(ps -p 1 -o comm= 2>/dev/null)" = "systemd" ]; then
  ok "systemd 已启用（PID 1 = systemd）。"
  SYS=1
else
  warn "systemd 未启用（PID 1 = $(ps -p 1 -o comm= 2>/dev/null || echo '?')）。"
  echo "      影响：若构建 Debian 时要在本机 chroot 进 arm64 rootfs，需要 qemu+binfmt 自动注册。"
  echo "      本 SDK 的 rootfs 是厂商预编译的 linaro-rootfs.img，多数情况用不到，先按原样跑。"
  echo "      真的报 qemu/binfmt 错再启用："
  echo "        printf '[boot]\\nsystemd=true\\n' | sudo tee /etc/wsl.conf"
  echo "        然后在 Windows PowerShell: wsl --shutdown  （重新进入 WSL 生效）"
  SYS=0
fi

# 尝试注册 binfmt（WSL 未开 systemd 时帮助 qemu 交叉执行）
if [ "$SYS" -eq 0 ] && [ -d /proc/sys/fs/binfmt_misc ] && [ -w /proc/sys/fs/binfmt_misc ]; then
  for reg in qemu-aarch64 qemu-arm; do
    command -v "$reg" >/dev/null 2>&1 || continue
    if [ ! -e "/proc/sys/fs/binfmt_misc/$reg" ]; then
      $SUDO tee /proc/sys/fs/binfmt_misc/register >/dev/null 2>&1 <<EOF && ok "已注册 binfmt: $reg" || warn "binfmt $reg 注册失败（不影响主流程）"
:$reg:M::\x7fELF\x02\x01\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x02\x00\xb7\x00:\xff\xff\xff\xff\xff\xff\xff\x00\xff\xff\xff\xff\xff\xff\xff\xff\xfe\xff\xff\xff:/usr/bin/$reg:OCF
EOF
    fi
  done
fi

# =============================================================================
step "8/8" "完成 · 后续编译命令"
# =============================================================================
cat <<EOF

$(printf "${C_OK}环境搭建完成。${C_0}")

  ★ 推荐：用配套编译脚本（非交互、已内置 Buildroot→Debian 顺序，规避 24.04 下 build.sh 的菜单卡顿）
      Windows 双击 : 开发资料\\sdk\\编译RK3568固件.bat        → 选 1
      WSL 终端     : bash /mnt/d/it/实习/电卫士/开发资料/sdk/编译RK3568固件.sh  → 选 1
      编译日志     : ~/rk3568_build_*.log    产物 : rockdev/GB-RK3568-*-v1.0.img

  工作目录 : $WORKDIR
  源码文件 : 212,001 个（.git 另占 5.6 GB）
  交叉编译器: SDK 自带 ARM GCC 10.3（不依赖系统 gcc）

  ── 单独编译（如只改 uboot / kernel） ─────────────────────
    cd $WORKDIR
    ./build.sh uboot
    ./build.sh kernel

  ── 全局编译（手动备选，教程顺序；24.04 下交互式 lunch 可能卡菜单，优先用上面的脚本） ──
    cd $WORKDIR
    ① 先编一次 Buildroot（Debian 编译的前置条件）
       ./build.sh lunch       # 选 1  ztl_rk3568_buildroot_defconfig
       ./build.sh
    ② 再编 Debian11（rootfs 已在 debian/linaro-rootfs.img）
       ./build.sh lunch       # 选 2  ztl_rk3568_debian_defconfig
       ./build.sh
    ③ 产物
       rockdev/GB-RK3568-buildroot*_v1.0.img
       rockdev/GB-RK3568-debian*_v1.0.img

  ── 若编译报 "python: command not found" ─────────────────
    sudo apt-get install -y python-is-python3   # 本脚本已尝试安装，如仍缺就手动补
EOF
ok "全部完成。"
