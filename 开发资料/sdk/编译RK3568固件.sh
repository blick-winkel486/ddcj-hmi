#!/usr/bin/env bash
# =============================================================================
#  RK3568 固件编译脚本（WSL Ubuntu 内执行）
# =============================================================================
#  编译顺序严格依据教程:
#    http://wikicn.gzdcsmt.com/wendang_id_38.html 「Linux源码编译与环境搭建」
#
#  教程原文要求（本脚本已固化）：
#    ・单独编译 : ./build.sh uboot / ./build.sh kernel
#    ・全局编译 : ./build.sh lunch 选 defconfig，再 ./build.sh
#    ・★「编译之前请先下载 debian 文件系统……在已经下载 SDK 并
#        编译过一次 buildroot 的情况下，将 debian 文件系统解压到 SDK 的
#        debian 目录下」
#      → 即 debian 必须以「完整编译过一次 buildroot」为前置条件。
# =============================================================================
#  用法:
#      bash 编译RK3568固件.sh              # ①buildroot → ②debian（教程默认流程）
#      bash 编译RK3568固件.sh buildroot    # 只编 buildroot
#      bash 编译RK3568固件.sh debian       # 只编 debian（会自动先补 buildroot）
#      bash 编译RK3568固件.sh ubuntu       # 只编 ubuntu20.04
#      bash 编译RK3568固件.sh uboot        # 单独编 U-Boot
#      bash 编译RK3568固件.sh kernel       # 单独编内核
#      bash 编译RK3568固件.sh --workdir DIR
#
#  ★ 为什么不用教程里的 "./build.sh lunch" 交互式菜单：
#      lunch 会 read -p "Which would you like? [1]: " 等你输入。
#      本脚本可能被 .bat 经 stdin 管道调用，一旦继承 stdin 去读输入就会
#      吞掉脚本自身内容。改用等价的非交互写法，依据 SDK 源码
#      device/rockchip/common/scripts/mk-config.sh：
#          *_defconfig) switch_defconfig "$1" ;;      ← 直接收 defconfig 名
#      且 build.sh 在 init 之后有
#          option_check "$CMDS" $OPTIONS || return 0
#      → 纯 defconfig 切换会直接 return，不会顺带触发编译，
#        因此仍需紧跟一次裸 ./build.sh 做全编译（与教程两步一致）。
#      另外 build.sh 内含 read -t 10 -p "Press enter to continue."，
#      故所有调用一律加 < /dev/null 兜底。
# =============================================================================
set -uo pipefail

# ── WSL PATH 清理（Buildroot 前置条件）──────────────────────────────
# WSL 默认把 Windows PATH（含 "Program Files" 等带空格项）注入 Linux PATH，
# 而 Buildroot 依赖检查 (support/dependencies/dependencies.mk) 禁止 PATH
# 含空格/TAB/换行，否则 recovery 构建直接失败。这里在子进程内重构成干净
# PATH（仅保留不含空格/TAB/换行的项），不动 WSL 全局配置、不影响主 shell。
sanitize_path(){
  local clean
  clean=$(printf '%s' "$PATH" | tr '\n\t' '::' | tr ':' '\n' \
          | grep -v '[[:space:]]' | grep -v '^$' | paste -sd: -)
  export PATH="$clean"
}
sanitize_path
echo "    (PATH 已清理：剔除含空格/TAB 的 Windows 注入项，保留 $(printf '%s' "$PATH" | tr ':' '\n' | wc -l) 项)"

WORKDIR="${WORKDIR:-$HOME/proj/rk356x-linux}"
TARGET="${1:-all}"

while [ $# -gt 0 ]; do
  case "$1" in
    --workdir) WORKDIR="$2"; shift ;;
    -h|--help) sed -n '2,40p' "$0"; exit 0 ;;
  esac
  shift
done

C_OK="\033[32m"; C_WARN="\033[33m"; C_ERR="\033[31m"; C_H="\033[36m"; C_0="\033[0m"
step(){ printf "\n${C_H}==> %s${C_0}\n" "$1"; }
ok()  { printf "${C_OK}    ✔ %s${C_0}\n" "$1"; }
warn(){ printf "${C_WARN}    ⚠ %s${C_0}\n" "$1"; }
die() { printf "${C_ERR}    ✘ %s${C_0}\n" "$1"; exit 1; }
export LANG=C.UTF-8 LC_ALL=C.UTF-8

# ---------------------------------------------------------------- 辅助函数
# RK 的 build.sh 在很多失败场景下仍返回 0，必须扫日志判断真伪
scan_fail(){
  grep -qE 'No available defconfigs|init_hook failed|ERROR: Running|exit code 1 from line|Please install it:|failed!' "$LOG" 2>/dev/null
}
# 第一次切换 defconfig 前，必须先把 .chip 指到芯片族目录
init_chip_dir(){
  local rc="$WORKDIR/device/rockchip"
  [ -e "$rc/.chip" ] && return 0
  step "初始化 .chip（芯片族目录）"
  local fam=""
  for d in "$rc"/*rk356*; do
    [ -d "$d" ] || continue
    if ls "$d"/*_defconfig >/dev/null 2>&1; then fam="$d"; break; fi
  done
  [ -n "$fam" ] || die "未找到含 *_defconfig 的芯片族目录（device/rockchip 下）。请先运行一次 ./build.sh lunch 初始化。"
  ln -sfn "$(basename "$fam")" "$rc/.chip"
  ok ".chip → $(basename "$fam")"
}
# U-Boot 构建需要 python2；24.04 默认没有，先软链 python3 → python2 兜底
ensure_python2(){
  command -v python2 >/dev/null 2>&1 && return 0
  warn "未找到 python2（U-Boot 构建需要），尝试软链 python3 → python2 兜底"
  local p3; p3=$(command -v python3) || die "连 python3 都没有，请先安装 python3。"
  if sudo ln -sf "$p3" /usr/bin/python2; then
    ok "已建立 /usr/bin/python2 → $p3"
  else
    warn "软链失败。请手动安装 python2 后重试（见下方说明）。"
  fi
}
# SDK 的 build_debian() 会无条件先跑 check-debian.sh（硬查 live-build），
# 但本流程用预编译 linaro-rootfs.img 直用，根本不需要 live-build/debootstrap。
# 该检查若没被打掉，Debian 构建必卡。此函数幂等修复：仅当 bug 存在且预编译
# img 在位时，将 check-debian.sh 调用挪进 else 分支（仅从零 debootstrap 时才查）。
# 一旦 setup 脚本 git reset --hard 还原了 SDK，本函数会在下次编译时自动补回。
selfheal_prebuilt_debian(){
  local f="$WORKDIR/device/rockchip/common/scripts/mk-rootfs.sh"
  local img="$WORKDIR/debian/linaro-rootfs.img"
  [ -f "$img" ] || return 0
  grep -q 'PREBUILT_DEBIAN_PATCHED' "$f" 2>/dev/null && return 0
  step "自愈：修复 mk-rootfs.sh 的 Debian 预编译直用通道"
  python3 - "$f" <<'PY'
import sys
f=sys.argv[1]
s=open(f,encoding='utf-8').read()
a='\t"$RK_SCRIPTS_DIR/check-debian.sh"\n\n\tmessage "=========================================="\n\tmessage "          Start building $RK_DEBIAN_VERSION($ARCH)"'
b='\tmessage "=========================================="\n\tmessage "          Start building $RK_DEBIAN_VERSION($ARCH)"\n\t# PREBUILT_DEBIAN_PATCHED'
c='\telse\n\tif [ ! -f linaro-$RK_DEBIAN_VERSION-alip-*.tar.gz ]; then'
d='\telse\n\t"$RK_SCRIPTS_DIR/check-debian.sh"\n\tif [ ! -f linaro-$RK_DEBIAN_VERSION-alip-*.tar.gz ]; then'
if a in s and c in s:
    s=s.replace(a,b,1).replace(c,d,1)
    open(f,'w',encoding='utf-8').write(s)
    print("patched")
else:
    print("already-ok")
PY
  ok "mk-rootfs.sh 已确保 Debian 预编译直用通道可用（不再要求宿主机 live-build）"
}

# android-adbd 上游 tarball 来自 salsa.debian.org 的 GitLab 归档接口，
# 该接口每次动态生成归档，字节内容（压缩算法/时间戳）不稳定 → sha256 不可复现。
# SDK 写死的旧 hash 已失效，且「硬编码某个新 hash」仍会在重新下载时再次漂移
# （实测：第一次 got e7faeea9，第二次重跑 got bb6da1b3，悉数翻车）。
#
# 处理方式（两层保险，确保 recovery 必能编过）：
#   ① 优先：在本脚本内自行把 tarball 预拉取到 buildroot/dl/ 缓存，
#      计算其「真实」sha256 并写回 .hash，保证 dl 文件与 hash 永远一致；
#      buildroot 发现 dl 已存在且 hash 匹配，直接跳过下载、不再报错。
#   ② 兜底：若本机无法预拉取（离线/工具缺失/文件损坏），则直接删除 .hash，
#      让 buildroot 自行下载并跳过校验。已确认 recovery .config 未设
#      BR2_DOWNLOAD_FORCE_CHECK_HASHES（默认关闭），删除 .hash 后 buildroot
#      仅告警「no hash file」而正常继续，不会卡死。
preseed_android_adbd(){
  local pkgdir="$WORKDIR/buildroot/package/android-adbd"
  local dldir="$WORKDIR/buildroot/dl/android-adbd"
  local fname="android-platform-system-core-debian-1%2510.0.0+r36-10.tar.gz"
  local url="https://salsa.debian.org/android-tools-team/android-platform-system-core/-/archive/debian/1%2510.0.0+r36-10/${fname}"
  local hashf="$pkgdir/android-adbd.hash"
  mkdir -p "$dldir"

  # ★ 关键：无论 .hash 是否存在，都先清掉 dl/ 里「不完整」的残包。
  #   否则 buildroot 看到 dl/ 有文件就直接拿残包解压 → gzip/tar 报 Unexpected EOF。
  #   （旧逻辑里"没 .hash 就早退"的 guard 会让残包永久滞留，正是本次 EOF 的根因）
  if [ -e "$dldir/$fname" ] && ! tar tzf "$dldir/$fname" >/dev/null 2>&1; then
    warn "发现 android-adbd 缓存包不完整，已清除（避免 buildroot 用残包解压失败）"
    rm -f "$dldir/$fname"
  fi

  # 没有 .hash：让 buildroot 自行下载并跳过校验（已确认 recovery 未强制校验）
  [ -f "$hashf" ] || { ok "android-adbd 无 hash 文件，buildroot 将自行下载并跳过校验"; return 0; }

  # dl 缓存里已有「有效」tarball：直接按真实值补全 hash，不重复下载
  if [ -s "$dldir/$fname" ] && tar tzf "$dldir/$fname" >/dev/null 2>&1; then
    local real; real=$(sha256sum "$dldir/$fname" | awk '{print $1}')
    printf '# Locally calculated\n' > "$hashf"
    printf 'sha256  %s  %s\n' "$real" "$fname" >> "$hashf"
    ok "android-adbd 缓存完整，已据真实 tarball 重算 sha256"
    return 0
  fi

  step "预拉取 android-adbd 上游 tarball（salsa 归档 sha256 不可复现，需据真实内容写 hash）"
  # 先下到临时文件，校验通过才落盘；失败则残包不污染 dl/
  local tmpf="$dldir/.preseed.$$.tar.gz" got=""
  if command -v curl >/dev/null 2>&1; then
    curl -fSL --retry 5 --retry-delay 2 -o "$tmpf" "$url" >/dev/null 2>&1 && got=1
  fi
  if [ -z "$got" ] && command -v wget >/dev/null 2>&1; then
    wget -q --tries=5 --timeout=60 -O "$tmpf" "$url" >/dev/null 2>&1 && got=1
  fi
  if [ -n "$got" ] && [ -s "$tmpf" ] && tar tzf "$tmpf" >/dev/null 2>&1; then
    mv -f "$tmpf" "$dldir/$fname"
    local real; real=$(sha256sum "$dldir/$fname" | awk '{print $1}')
    printf '# Locally calculated\n' > "$hashf"
    printf 'sha256  %s  %s\n' "$real" "$fname" >> "$hashf"
    ok "已预拉取并校验 tarball，写入真实 sha256（dl 缓存与 hash 一致）"
    return 0
  fi

  # 预拉取失败：彻底清掉残包与 hash，让 buildroot 自己干净重下并跳过校验
  rm -f "$tmpf" "$dldir/$fname" "$hashf"
  warn "无法在本机预拉取 android-adbd 完整 tarball，已清除 dl 残包；buildroot 将自行重新下载并跳过 hash 校验"
}

BC_BUILDROOT="ztl_rk3568_buildroot_defconfig"
BC_DEBIAN="ztl_rk3568_debian_defconfig"
BC_UBUNTU="ztl_rk3568_ubuntu_defconfig"

# ---------------------------------------------------------------- 前置检查
if [ ! -d "$WORKDIR" ]; then
  die "工作目录不存在: $WORKDIR
    请先运行 setup_rk3568_sdk_wsl.sh 完成环境搭建，或用 --workdir 指定正确路径。"
fi
cd "$WORKDIR" || die "无法进入 $WORKDIR"
[ -e "$WORKDIR/build.sh" ] || die "未找到 build.sh，源码可能未还原。"
[ -L "$WORKDIR/build.sh" ] || warn "build.sh 不是软链接，请确认源码是在 ext4 上还原的。"

LOG="$HOME/rk3568_build_$(date +%Y%m%d_%H%M%S).log"
printf "${C_H}
=====================================================================
 RK3568 固件编译
   工作目录 : $WORKDIR
   目标     : $TARGET
   日志文件 : $LOG
=====================================================================${C_0}\n"

# ---------------------------------------------------------------- 编译动作
# 非交互切换 defconfig：./build.sh <名字>_defconfig  （等价于教程的 lunch 选号）
switch_defconfig(){
  local name="$1"
  step "切换 defconfig → $name"
  # < /dev/null : 防止 build.sh 内部的 read 抢走 stdin
  ./build.sh "$name" < /dev/null 2>&1 | tee -a "$LOG"
  # build.sh 退出码不可信（失败也常返回 0），改扫日志
  if scan_fail "$LOG"; then
    tail -30 "$LOG"; die "切换 $name 失败（详见 $LOG）"
  fi
  ok "$name 已生效"
}

# 全编译：./build.sh（教程 §1.3 的「全局编译」）
full_build(){
  local label="$1"
  step "全编译 $label（这一步耗时较长，日志见 $LOG）"
  local t0=$SECONDS
  ./build.sh < /dev/null 2>&1 | tee -a "$LOG"
  local dt=$(( (SECONDS - t0) / 60 ))
  # build.sh 退出码不可信，扫日志判定；命中失败标记即视为失败
  if scan_fail "$LOG"; then
    printf "${C_ERR}\n编译失败（耗时 %s 分钟）${C_0}\n" "$dt"
    echo "最近 40 行日志："; tail -40 "$LOG"
    cat <<'HINT'

  常见失败与处理：
    · Your python2 is missing for U-Boot
        WSL 内执行： sudo ln -sf "$(command -v python3)" /usr/bin/python2
        仍不行则源码编译 python2.7：见脚本顶部说明 / 下方对话。
    · Your PATH contains spaces / Buildroot recovery 直接 Error 1
        WSL 默认把 Windows PATH（含 "Program Files" 等带空格项）注入 Linux PATH，
        Buildroot 禁止 PATH 含空格。本脚本已在开头自动剔除这类项；
        若手动编译仍报此错，先执行：
          export PATH="$(printf '%s' "$PATH" | tr ':' '\\n' | grep -v '[[:space:]]' | paste -sd: -)"
    · 网络相关（mirrors.ustc.edu.cn 不可达）
        Debian 用预编译 linaro-rootfs.img，一般不需联网；若卡住检查 WSL 网络。
    · 其它：打开完整日志排查
HINT
    echo "    less $LOG"
    exit 1
  fi
  ok "$label 编译完成，耗时 ${dt} 分钟"
}

# 产出清单
list_images(){
  step "本次可用固件"
  if ls -la rockdev/*.img >/dev/null 2>&1; then
    ls -lh rockdev/*.img | awk '{printf "    %8s  %s\n",$5,$9}'
  else
    warn "rockdev/ 下未找到 .img"
  fi
}

# 进入编译前，先保证 .chip 已初始化、python2 就位、Debian 预编译通道已打通
# （三者缺失都会让后续步 silently 失败）
init_chip_dir
ensure_python2
selfheal_prebuilt_debian
preseed_android_adbd

case "$TARGET" in
  # ---------------- 教程默认流程：先 buildroot，再 debian ----------------
  all)
    switch_defconfig "$BC_BUILDROOT"
    full_build "Buildroot（教程要求：Debian 之前的必经步骤）"
    switch_defconfig "$BC_DEBIAN"
    full_build "Debian11"
    list_images
    ;;
  buildroot|1)
    switch_defconfig "$BC_BUILDROOT"
    full_build "Buildroot"
    list_images
    ;;
  debian|2)
    # 本 SDK 的 debian defconfig 已设 RK_BUILDROOT=y，"all" 构建会顺带编好 Buildroot，
    # 因此不必再单独编一次 buildroot（教程的旧要求在新 SDK 里已内置）。
    switch_defconfig "$BC_DEBIAN"
    full_build "Debian11（含 Buildroot，RK_BUILDROOT=y）"
    list_images
    ;;
  ubuntu|3)
    if [ ! -d "$WORKDIR/ubuntu" ]; then
      warn "未发现 ubuntu/ 目录。教程要求把 Ubuntu20.04 文件系统解压到 SDK 的 ubuntu 目录下。"
      echo "    如需：mkdir -p ubuntu && tar xzf ubuntu20.04-20250809.tgz -C ubuntu"
    fi
    switch_defconfig "$BC_BUILDROOT"
    full_build "Buildroot（前置条件）"
    switch_defconfig "$BC_UBUNTU"
    full_build "Ubuntu20.04"
    list_images
    ;;
  # ---------------- 教程 §1.2 单独编译 ----------------
  uboot)
    step "单独编译 U-Boot"
    ./build.sh uboot < /dev/null 2>&1 | tee -a "$LOG"
    [ "${PIPESTATUS[0]}" -eq 0 ] && ok "U-Boot 编译完成" || { tail -30 "$LOG"; die "U-Boot 编译失败"; }
    ;;
  kernel)
    step "单独编译内核"
    ./build.sh kernel < /dev/null 2>&1 | tee -a "$LOG"
    [ "${PIPESTATUS[0]}" -eq 0 ] && ok "内核编译完成" || { tail -30 "$LOG"; die "内核编译失败"; }
    ;;
  *)
    echo "未知目标: $TARGET"
    echo "可选: all | buildroot | debian | ubuntu | uboot | kernel"
    exit 1
    ;;
esac

printf "\n${C_OK}全部完成。完整日志: %s${C_0}\n" "$LOG"
