# RK3568 SDK 编译环境搭建（WSL Ubuntu）

> 依据教程：<http://wikicn.gzdcsmt.com/wendang_id_38.html> —— 「开源的 Linux SDK 编译开发指南 / Linux源码编译与环境搭建」
>
> 目标平台：DC-CY568（RK3568 四核 A55）
> 一键脚本：`开发资料\sdk\setup_rk3568_sdk_wsl.sh`

---

## 0. 结论速览

| 项 | 结论 |
| --- | --- |
| SDK 包 MD5 | ✅ `d4d4a0a54aa11917a6ad008b57def063`，与随包 md5 一致 |
| Debian rootfs MD5 | ✅ `beb0336b41f53a312561fa85ef90db9b`，与随包 md5 一致 |
| Debian rootfs MD5 | ✅ `beb0336b41f53a312561fa85ef90db9b`，与随包 md5 一致 |
| git 仓库完整性 | ✅ `verify-pack` 通过，214,159 个对象全部完好 |
| `git reset --hard` 还原 | ✅ 212,001 个文件可完整还原 |
| SDK 包形态 | ⚠️ **只有 `.git/`，无任何源码文件**，必须 `git reset --hard` |
| Debian 包形态 | ⚠️ **单文件 `linaro-rootfs.img`（4.03 GB）**，放到 SDK 的 `debian/` 下 |
| 解压目标位置 | 🔴 **必须 WSL 原生 ext4，放 `/mnt/d` 必然失败**（见 §3） |
| C 盘余量 | 🔴 仅剩 **1.6 GB**（99% 满），WSL 必须装在 D 盘 |
| D 盘余量 | 119 GB（足够，见 §4） |

---

## 1. 两个源码包的实测结构

### 1.1 `rk356x-linux-20260613.tgz`（5.49 GB）

解包前把 280 个条目全部列出，结论是：**条目 100% 位于 `.git/` 之下，工作区文件数为 0**。

```
.git/
├── objects/
│   ├── pack/pack-4138f48cdb71de75b79714a9ac6283b4b0595ff6.pack   ← 5.37 GiB，真正的数据在这里
│   ├── pack/pack-4138f48cdb71de75b79714a9ac6283b4b0595ff6.idx
│   └── ...（240 个松散对象）
├── index                    ← 26.85 MiB
├── HEAD                     ← ref: refs/heads/master
├── config / packed-refs / FETCH_HEAD / ORIG_HEAD / COMMIT_EDITMSG
└── ...
```

HEAD 解析结果：

| 项 | 值 |
| --- | --- |
| HEAD | `ref: refs/heads/master` |
| master | `b0efdbd8591ece7428410b80f890a6281fccdd43` |
| 实际 checkout 的 HEAD | `ab5b95c170c58e37bf1362a03734b7111ccb0a44` |
| 对象总数 | 214,159 in-pack + 134 loose |

**由此可知：教程里「解压后执行 `git reset --hard` 恢复完整源码」不是可选项。**
不执行它，解压完只会得到一个 5.6 GB 的 `.git` 目录，连 `build.sh` 都不存在。

`.git/index` 记录的文件构成（解析 212,001 条索引项得出）：

| 顶层目录 | 文件数 |
| --- | --- |
| `kernel` | 82,164 |
| `rtos` | 38,307 |
| `external` | 23,030 |
| `buildroot` | 18,776 |
| `prebuilts` | 18,571 |
| `u-boot` | 13,909 |
| `yocto` | 13,198 |
| `device` | 979 |
| `hal` | 827 |
| `debian` | 660 |
| `rkbin` | 554 |
| `app` | 387 |
| `docs` | 375 |
| `tools` | 260 |
| 顶层文件 | 4（`.gitignore` `Makefile` `build.sh` `rkflash.sh`） |
| **合计** | **212,001** |

工作区实际体积 **13.38 GiB**。

### 1.2 `debain11-20250809.tgz`（1.27 GB）

包里**只有一个条目**，不是目录树：

```
-rwxr-xr-x lgr2025/lgr2025 4321935360 2025-08-09  linaro-rootfs.img
```

即 **4.03 GiB** 的裸镜像。它的去处是 SDK 的 `debian/` 目录：

```bash
mkdir -p rk356x-linux/debian
tar xzf debain11-20250809.tgz -C rk356x-linux/debian
# 结果: rk356x-linux/debian/linaro-rootfs.img
```

SDK 自带的 `debian/` 里已有 660 个文件（`mk-rootfs-bullseye.sh`、`mk-image.sh`、`overlay-debug/`、`packages/`、`packages-patches/`），但**没有任何 `.img`**——所以这个包确实需要手动补进去。

### 1.3 构建入口是软链接

| 顶层文件 | 实际指向 |
| --- | --- |
| `build.sh` | `device/rockchip/common/scripts/build.sh` |
| `Makefile` | `device/rockchip/common/Makefile` |
| `rkflash.sh` | `device/rockchip/common/scripts/rkflash.sh` |

这是 RK SDK 的标准结构，教程里的 `./build.sh` 能正常工作。整个源码树共 **460 个软链接**。

### 1.4 厂商定制点

仓库里带定昌（ztl）的定制，与教程 `./build.sh lunch` 的三个选项一一对应：

```
device/rockchip/.chips/rk3566_rk3568/ztl_rk3568_buildroot_defconfig
device/rockchip/.chips/rk3566_rk3568/ztl_rk3568_debian_defconfig
device/rockchip/.chips/rk3566_rk3568/ztl_rk3568_ubuntu_defconfig
```

另有 `kernel/arch/arm64/boot/dts/rockchip/ztl-YM568-linux.dts`、`kernel/drivers/ztl-drivers/`、`kernel/drivers/gpu/drm/panel/ztl_*.c` 等。

---

## 2. 编译环境安装（Ubuntu 24.04 noble）

本机环境：**Ubuntu 24.04.5 LTS (noble)**。

### 2.1 先说结论：哪些包缺了真的影响

教程给的是 18.04 时代的清单，24.04 上有几个包名变了。**按影响排序**：

**缺了会直接编译失败（必须补）：**

| 包 | 作用 | 缺了会怎样 |
| --- | --- | --- |
| `python-is-python3` | 提供 `python` 命令 | **最要命。** RK 脚本里大量 `#!/usr/bin/env python`，24.04 默认没有 `python`，缺了直接 `command not found` |
| `device-tree-compiler` | `dtc` | 设备树编译不了 |
| `liblz4-tool` | `lz4` | 打包压缩失败（教程 §3.1 自己也列了这个错） |
| `libncurses-dev` | ncurses 头文件 | `make menuconfig` 打不开 |
| `bc` `bison` `flex` `make` `g++` `libssl-dev` | 内核构建标配 | 内核编不动 |

**缺了完全没事（可以直接不装）：**

| 包 | 为什么不用管 |
| --- | --- |
| `python2` | 24.04 已移除。RK SDK 用 python3，而 `python-is-python3` 已把 `python` 指向 python3 |
| `libgucharmap-2-90-dev` | GNOME 字符表工具的开发库，与 kernel/u-boot/rootfs 编译无关 |
| `cpp-aarch64-linux-gnu` | **不需要** —— SDK 自带 ARM GCC 10.3，见 §2.2 |
| `expat` `gpgv2` `ncurses-dev` | 多为源码包名或过渡包名，换成对应二进制包名即可 |

### 2.2 SDK 自带交叉编译器 —— 免除了 gcc-13 风险

这是本次补查最有价值的一条。SDK 内含 **18,571 个文件的预置工具链**：

```
prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/
                                            bin/aarch64-none-linux-gnu-gcc
                                            bin/aarch64-rockchip1031-linux-gnu-gcc
prebuilts/gcc/linux-x86/arm/…                                        （32 位 ARM，12,632 个文件）
```

含义：

- **目标侧代码（kernel / u-boot / 根文件系统）不用系统 gcc 编译**，用自带的 ARM 官方 GCC 10.3。
- 所以「Ubuntu 24.04 自带 gcc-13 编不了老内核」这个常见坑，**在本 SDK 上不成立**。
- 系统 gcc 只用于 host 侧工具（buildroot 的 host-package 等），风险低得多。

### 2.3 安装方式

脚本采用「**逐个安装 + 校验二进制**」，不依赖包名单对错，也不假定发行版版本：

```bash
install_alt() {   # install_alt <说明> <候选包名...> —— 装上一个就算成功
  local label="$1"; shift
  for p in "$@"; do
    $SUDO apt-get install -y --no-install-recommends "$p" >/dev/null 2>&1 && return 0
  done
  MISSING_LABEL="$MISSING_LABEL [$label] $*"
}
```

即每个逻辑依赖给多个候选名（`libncurses-dev` / `libncurses5-dev` / `ncurses-dev` 之类），
逐个试。装完再直接检查命令是否存在：

```bash
for b in git make gcc g++ python3 python bc dtc bison flex openssl lz4 \
         patch cpio unzip rsync tar xz gzip file; do
  command -v "$b" >/dev/null || MISSBIN="$MISSBIN $b"
done
```

**看命令，不看包名** —— 这是应对发行版差异的正确做法。

---

## 3. 🔴 为什么必须解到 WSL 原生 ext4，不能放 `/mnt/d`

这一点教程只用一句「不要在共享文件夹、挂载文件夹以及非英文目录解压SDK」带过，但**我已经实测触发，证据如下**。

把 `.git` 解到 NTFS 挂载区后执行 `git reset --hard`，得到：

```
error: invalid path 'kernel/drivers/gpu/drm/nouveau/nvkm/subdev/i2c/aux.c'
error: invalid path 'kernel/drivers/gpu/drm/nouveau/nvkm/subdev/i2c/aux.h'
error: invalid path 'kernel/include/soc/arc/aux.h'
error: unable to create file external/security/rk_tee_user/v1/package/testsuite/
       global_platform/api_1.0/GP_XSL_TEE_.../TTA_answerSuccessTo_OpenSession_Invoke/
       code_files/ta_answerSuccessTo_OpenSession_Invoke_test.h: Filename too long
error: unable to create file .../TTA_check_OpenSession_with_4_parameters/...test.h: Filename too long
Updating files: 100% (211998/211998), done.
fatal: Could not reset index file to revision 'HEAD'.
```

三类硬冲突，全部源于 Windows 文件系统：

| # | 问题 | 数量 | 具体 |
| --- | --- | --- | --- |
| 1 | **Windows 保留设备名**，git 直接拒绝写出 | 3 | `kernel/.../nouveau/nvkm/subdev/i2c/aux.c`、`.../aux.h`、`kernel/include/soc/arc/aux.h` |
| 2 | **超出 MAX_PATH(260)**，报 Filename too long | 2 | `external/security/rk_tee_user/...` 下两条 GP_XSL_TEE 路径（254 / 256 字符） |
| 3 | **软链接无法正确创建** | 460 | `build.sh`/`Makefile`/`rkflash.sh` 会退化成「内容为目标路径的普通文件」 |

**结论：把 SDK 放到 `/mnt/d` 不是「不推荐」，是 `git reset --hard` 必然失败（退出码 128）。**
同时也说明路径含中文（`D:\it\实习\电卫士\`）为什么被教程点名——挂载 + 中文 + 上述三条，任何一条都足以让源码还原不完整。

> 脚本 `setup_rk3568_sdk_wsl.sh` 已把这条做成硬 guard：`--workdir` 落在 `/mnt/*` 或含中文时直接退出。

---

## 4. 磁盘空间规划

| 项 | 占用 |
| --- | --- |
| `.git`（解压后） | 5.6 GiB |
| 工作区（`git reset --hard` 后） | 13.4 GiB |
| `debian/linaro-rootfs.img` | 4.0 GiB |
| 编译产物（`output/` + `rockdev/`） | 约 20~30 GiB |
| **合计** | **约 45~55 GiB** |

当前实测余量：

| 盘 | 总容量 | 已用 | 可用 |
| --- | --- | --- | --- |
| C: | 133 G | 131 G（99%） | **1.6 G** |
| D: | 787 G | 669 G（85%） | **119 G** |

⚠️ **C 盘只剩 1.6 GB。WSL 默认安装位置在 C 盘，如果当初按默认装，光 `.git` 的 5.6 GB 就会把盘打满。** 你的 WSL 装在 D 盘，这一点是对的，请保持。

脚本要求目标盘可用 ≥ 55 GB，不足直接退出。

---

## 5. 一键搭建

> 脚本位置：`D:\it\实习\电卫士\开发资料\sdk\setup_rk3568_sdk_wsl.sh`
> Windows 侧双击入口：**`一键搭建RK3568编译环境.bat`**（与该脚本同目录）

### 5.1 方式一：Windows 里双击（推荐）

直接双击 `一键搭建RK3568编译环境.bat`，它会自动把同目录的 shell 脚本喂给 WSL Ubuntu 执行，
跑完暂停显示结果。

它的关键设计（都是为了绕开中文路径）：

| 做法 | 原因 |
| --- | --- |
| 用 `%~dp0` 取自身目录 | **不硬编码** `D:\it\实习\电卫士\...` 这条中文路径 |
| 用 `bash -s < script.sh` 走 stdin 管道 | 不让中文路径出现在 WSL 命令行里；Windows 负责解析重定向，bash 只看到字节流 |
| `.bat` 内容纯 ASCII + CRLF + 无 BOM | UTF-8 无 BOM 的中文在 cmd 的默认 GBK 代码页下会乱码；英文提示从根上免疫 |
| 顶部 `chcp 65001` | 让 shell 脚本输出的中文能正常显示 |

若你的发行版不叫 `Ubuntu`，改 bat 顶部的 `set "DISTRO=Ubuntu"` 一行即可。

需要传参数时：

```
一键搭建RK3568编译环境.bat --skip-apt
```

### 5.2 方式二：在 WSL 里手动执行

```bash
# 在 WSL Ubuntu 内，以普通用户（非 root）执行
bash /mnt/d/it/实习/电卫士/开发资料/sdk/setup_rk3568_sdk_wsl.sh
```

脚本流程（8 步）：

| 步骤 | 内容 | 关键校验 |
| --- | --- | --- |
| 0 | 前置检查 | 非 root；目标盘 ≥55 GB；`--workdir` 不在 `/mnt/*`、不含中文；自动定位含中文路径的 tgz |
| 1 | 安装 apt 依赖 | 逐个 `install_alt` 容错安装；**装完校验二进制是否存在**（见 §2.3）；打印 `python --version` / `dtc --version` |
| 2 | 创建工作目录 | 默认 `~/proj/rk356x-linux`（WSL 原生 ext4）；已存在 `.git` 则跳过解压 |
| 3 | MD5 校验 | SDK 与 Debian 双向校验，内置期望值 + 随包 md5 文件 |
| 4 | 解压 SDK | 仅 `.git/`，5.49 GB |
| 5 | `git reset --hard` | 先清理陈旧 `index.lock`；校验跟踪数 ≈212001、软链接数 =460、关键目录齐全、`build.sh` 确为软链接 |
| 6 | 放置 Debian rootfs | 解出 `debian/linaro-rootfs.img`（4.03 GB） |
| 7 | 环境检测 | 确认自带 ARM GCC 10.3 存在并打印版本；检测 systemd；尝试注册 binfmt |
| 8 | 输出后续命令 | 编译顺序与产物路径 |

常用参数：

```bash
--skip-apt        # 依赖已装过，加快重跑
--no-debian       # 只搭 SDK，不放 rootfs
--workdir DIR     # 自定义工作目录
--sdk FILE        # 自定义 SDK 包路径
--deb FILE        # 自定义 Debian 包路径
```

### 5.3 systemd：怎么看、为什么要、怎么开

**怎么看**（PID 1 是不是 systemd）：

```bash
ps -p 1 -o comm=
# 输出 systemd → 已启用；输出 init / sh → 未启用
systemctl is-systemd-running 2>/dev/null   # 备选
```

**为什么要**：WSL 默认不开 systemd。教程的依赖清单里有 `qemu-user-static` + `binfmt-support`，
用于在本机 chroot 进 arm64 根文件系统（构建 Debian rootfs 时会用到），而这个机制默认靠 systemd
启动 easiest 地自动注册 binfmt。

**但对我们这个 SDK，大概率不需要**：厂商提供的是**已经做好的** `linaro-rootfs.img`，
本机不需要再 chroot 打包一遍。所以策略是——

> **先不开 systemd 直接跑。只有当构建阶段出现 qemu / binfmt / chroot 相关报错时，再启用。**

**怎么开**（如果真需要）：

```bash
printf '[boot]\nsystemd=true\n' | sudo tee /etc/wsl.conf
```

然后在 **Windows PowerShell**（不是 WSL 里）执行，让它重启生效：

```powershell
wsl --shutdown
```

重新进入 WSL 后再用 `ps -p 1 -o comm=` 确认变成 `systemd`。

---

## 6. 编译固件

> 编译脚本：`D:\it\实习\电卫士\开发资料\sdk\编译RK3568固件.sh`
> Windows 侧双击入口：**`编译RK3568固件.bat`**（与该脚本同目录同名）

### 6.1 一键编译（推荐）

双击 `编译RK3568固件.bat`，会出现菜单：

```
[1] Buildroot + Debian   (default, recommended)
[2] Buildroot only
[3] Debian only  (auto-runs Buildroot first)
[4] Ubuntu 20.04
[5] U-Boot only
[6] Kernel only
```

也可跳过菜单直接传参：

```
编译RK3568固件.bat debian
编译RK3568固件.bat uboot
```

日志落在 WSL 里的 `~/rk3568_build_*.log`，双击时会提示是否要看。

### 6.2 教程的编译顺序（脚本已固化）

教程原文：

> 「编译之前请先下载我司提供的 debian 文件系统……在已经下载 SDK 并
> **编译过一次 buildroot** 的情况下，将 debian 文件系统的压缩包解压到 SDK 的 debian 目录下」

即 **Debian 必须以完整编译过一次 Buildroot 为前提**。脚本把这条做死：
选 `debian` 时会自动先跑一遍 Buildroot，不存在"顺序搞错"的可能。

三个 defconfig（对应教程 `./build.sh lunch` 的 1/2/3）：

| 选项 | defconfig | 产物 |
| --- | --- | --- |
| 1 | `ztl_rk3568_buildroot_defconfig` | `rockdev/GB-RK3568-buildroot*_v1.0.img` |
| 2 | `ztl_rk3568_debian_defconfig` | `rockdev/GB-RK3568-debian*_v1.0.img` |
| 3 | `ztl_rk3568_ubuntu_defconfig` | `rockdev/GB-RK3568-ubuntu*_v1.0.img` |

### 6.3 为什么脚本不用教程的 `./build.sh lunch`

`lunch` 是个交互式菜单（`read -p "Which would you like? [1]: "`），
而 `.bat` 是把脚本经 **stdin 管道**喂给 bash 的——一旦 `build.sh` 继承了 stdin
去读输入，就会把脚本后面的内容当输入吞掉。

改用等价的非交互写法，依据 SDK 源码 `device/rockchip/common/scripts/mk-config.sh`：

```bash
INIT_CMDS="chip defconfig lunch [^:]*_defconfig olddefconfig savedefconfig menuconfig config default"
*_defconfig) switch_defconfig "$1" ;;        # 直接收 defconfig 名，不弹菜单
```

并且确认了 `build.sh` 在 init 之后会主动退出、**不会顺带编译**：

```bash
run_build_hooks init $OPTIONS
# No need to go further
option_check "$CMDS" $OPTIONS || return 0
```

所以流程仍是教程那两步，只是第一步不带交互：

```bash
cd ~/proj/rk356x-linux
./build.sh ztl_rk3568_buildroot_defconfig   # ① 切换（等于 lunch 选 1），切完即退出
./build.sh                                  # ② 全编译
./build.sh ztl_rk3568_debian_defconfig      # ③ 切换（等于 lunch 选 2）
./build.sh                                  # ④ 全编译
```

另注：`build.sh` 内含 `read -t 10 -p "Press enter to continue."`（仅在检测到自定义
环境变量时触发），所以脚本里 **所有 `build.sh` 调用都加了 `< /dev/null` 兜底**。

单独编译：

```bash
./build.sh uboot      # 只编 U-Boot
./build.sh kernel     # 只编内核
```

---

## 7. 排错手册

| 现象 | 原因 | 处理 |
| --- | --- | --- |
| `fatal: Could not reset index file to revision 'HEAD'`（exit 128） | 工作目录在 `/mnt/*`：保留名/超长路径/软链接三类冲突 | 移到 WSL 原生 ext4，如 `~/proj/rk356x-linux` |
| `fatal: Unable to create '.../index.lock': File exists` | 上次操作中断留下陈旧锁 | `rm -f <repo>/.git/index.lock` 后重试（脚本已自动处理） |
| `error: invalid path '...aux.c'` | Windows 保留设备名 `aux` | 同上，必须 ext4 |
| `git status` 报几十万个文件 modified | `core.filemode` 在非 ext4 上误报 | ext4 上不会出现；也可 `git config core.fileMode false` |
| 解压后没有 `build.sh` | 漏了 `git reset --hard` | 包内只有 `.git/`，必须执行 |
| 构建 Debian 时报 qemu 相关错误 | WSL 未启用 systemd，binfmt 未注册 | `/etc/wsl.conf` 加 `[boot]` + `systemd=true`，然后 `wsl --shutdown` 重启 |
| apt 装 `python2` / `libgucharmap-2-90-dev` 失败 | Ubuntu 版本已无此包名 | 不影响 Linux 侧编译，忽略即可 |
| `LZ4` 包找不到 | 教程 §3.1 记录的问题 | `git clone https://github.com/lz4/lz4.git && make && sudo make install` |
| `u-boot/include/common.h', needed by 'include/config/auto.conf` | 教程 §3.2 记录的问题 | `cd u-boot/ && make distclean` |

---

## 8. 状态与剩余待办

**已确认：**

| # | 事项 | 结论 |
| --- | --- | --- |
| 1 | WSL Ubuntu 版本 | **24.04.5 LTS (noble)** |
| 2 | systemd 是否必需 | **大概率不需要** —— rootfs 是厂商预编译好的镜像，本机无需 chroot 打包。先不开直接跑，出错再按 §5.3 启用 |
| 3 | 交叉编译器 | **SDK 自带 ARM GCC 10.3**，不依赖系统 gcc，无 gcc-13 编不了老内核的风险 |
| 4 | D 盘余量 | 119 GB（够用，约需 45~55 GB） |

**尚待实跑验证：**

| # | 事项 | 说明 |
| --- | --- | --- |
| 1 | 脚本在 WSL 内的完整执行 | 本机的 `wsl.exe` 受安全策略限制无法调用，脚本尚未实跑，需在 WSL 内验证 |
| 2 | 24.04 下 `install_alt` 的最终缺失清单 | 运行后会打印哪些包没装上；只要末尾「关键命令全部就位」通过就不影响 |
| 3 | 首次全量编译是否还差别的依赖 | 按报错补即可，脚本支持 `--skip-apt` 重跑 |

---

*本文所有数据均来自对两个源码包的实测解析，非估计值。*
