# master/ — 宿主侧程序（Linux）

`master/` 放运行在 Linux 宿主机上的程序。路线图见仓库根目录 README.md：

| 目录 | 内容 |
|---|---|
| `master/` | 宿主侧：`svgpu.ko` 内核模块 + 后续的 `svgpud` 守护进程（本目录） |
| `slave/` | 客户机侧：Windows WDDM 驱动（KMD + UMD，尚未开始） |

当前进度：**M0**（虚拟 PCI 设备 + IOMMU group + VFIO 可分配）。

## M0 做什么

`svgpu.ko` 加载后，宿主上会凭空出现一张 PCI 设备：

```
0001:00:00.0 Display controller [0300]: 5356:0001
        Region 0: Memory at <host 分配的地址> (64-bit, non-prefetchable) [size=4K]
        Capabilities: [40] MSI-X: Enable- Count=8 Masked-
        Capabilities: [50] Power Management version 3
                             ^^^ 实际是 PCIe endpoint 能力
```

这张设备：

- 由模块创建虚拟 PCI host bridge（domain 1，bus 0，slot 0），PCI core 正常扫描出来；
- 有自己的 IOMMU group（模块注册了一个软件 IOMMU，只认自己的 fake domain）；
- 可以被 libvirt/virt-manager 当成“PCI Host Device”分配，绑定 `vfio-pci`；
- Windows 客户机里看到的是“显示控制器”未知设备（错误码 28）。

对应验收 A1–A4。**M0 不做**：BAR0 寄存器读写、门铃、MSI-X 触发、`/dev/svgpu`、`svgpud`。这些是 M1。

## 目录

```
master/
  Makefile            kbuild 包装（out-of-tree 编译）
  svgpu.h             共享定义：设备 ID、BAR 布局、结构体
  svgpu_compat.h      内核 API 版本开关（6.15 前后 IOMMU 回调不同）
  svgpu_main.c        模块生命周期、虚拟 host bridge、MMIO window
  svgpu_cfg.c         config space 仿真、BAR sizing、pci_ops
  svgpu_iommu.c       软件 IOMMU（probe/group/paging domain）
  scripts/
    check-env.sh      检查工具链、内核头、CONFIG_*、Secure Boot/lockdown
    probe-kernel.sh   打印本机内核里相关 API 的真实签名（用于适配编译）
    build.sh          编译，失败时只打印错误行
    load.sh           insmod + 打印 dmesg / lspci / sysfs
    verify-m0.sh      按 A1、A3 逐项检查，可加 --vfio 验证 VFIO 绑定
    unload.sh         rmmod（先摘掉 vfio-pci 绑定）
    report.sh         一次性收集所有现场信息到一个 txt
```

## 构建

Fedora 上需要内核头文件和编译器：

```bash
sudo dnf install -y kernel-devel-$(uname -r) kernel-headers gcc make
bash scripts/check-env.sh
bash scripts/build.sh
```

`build.sh` 成功时输出 `svgpu.ko`；失败时把 `master/build.log` 里的
`error:` 行贴回来（一般 10–30 行）。

## Secure Boot 与模块签名

Fedora 开着 Secure Boot 时会拒绝未签名模块（`insmod: Key was rejected by service`，
dmesg 里是 `Loading of unsigned module is rejected`）。两条路：

**A. 关掉 Secure Boot**（测试机最省事）：UEFI 设置里关闭，重启即可。

**B. 用 MOK 签名**（保留 Secure Boot）：

```bash
bash master/scripts/build.sh
sudo bash master/scripts/sign-module.sh    # 第一次：生成密钥，提示 enroll
sudo mokutil --import master/keys/svgpu-mok.der
sudo reboot
# 重启后蓝色的 MokManager 界面：Enroll MOK -> Continue -> Yes -> 输入刚才设的密码 -> 重启
sudo bash master/scripts/sign-module.sh    # 第二次：真正签名并校验
```

每次重新编译 `.ko` 后都要再跑一次 `sign-module.sh`（签名不会保留）。
密钥放在 `master/keys/`，已 gitignore，私钥权限 0600。

## VFIO 与中断重映射（VM 启动报 Operation not permitted）

在 virt-manager 里加完这张卡、启动虚拟机时可能报：

```
qemu-system-x86_64: -device vfio-pci,host=0001:00:00.0: vfio 0001:00:00.0:
failed to setup container for group 33: Failed to set iommu for container:
Operation not permitted
```

原因不是权限，也不是 IOMMU group 没建好，而是 VFIO type1 的 **MSI 隔离检查**：
`msi_device_has_isolated_msi()` 先看设备的 MSI 域有没有
`IRQ_DOMAIN_FLAG_ISOLATED_MSI`，没有就回落到 `arch_is_isolated_msi()`（宿主有没有开
VT-d/AMD-Vi 的中断重映射）。软件 IOMMU 造出来的设备没有 MSI 域，宿主又没开中断重映射时，
这条检查必然失败，VFIO 直接返回 `-EPERM`。

两种解法：

1. **开发机**：允许“不安全”中断（只影响 VFIO 的加固，不影响我们的假设备，因为它没有真实 DMA）：

   ```bash
   sudo bash master/scripts/vfio-allow-unsafe.sh
   ```

   脚本会设置 `/sys/module/vfio_iommu_type1/parameters/allow_unsafe_interrupts=1`，
   并写入 `/etc/modprobe.d/svgpu-vfio-noiommu.conf` 持久化。

2. **干净解法**：BIOS/UEFI 里打开 VT-d / AMD-Vi 并确保中断重映射生效，重启后
   `arch_is_isolated_msi()` 返回 true，就不需要上面的参数了。

## 虚拟机起不来：RLIMIT_MEMLOCK

加了这张卡之后启动虚拟机，宿主 dmesg 里出现：

```
vfio_pin_pages_remote: RLIMIT_MEMLOCK (9663676416) exceeded
```

VFIO 必须把客户机整块内存 pin 住；QEMU 进程的 memlock 上限不够，DMA 映射就会失败、
虚拟机直接退出。修法：

```bash
sudo bash master/scripts/fix-memlock.sh
```

脚本会给 `virtqemud`（或 `libvirtd`）写一个 systemd drop-in
`LimitMEMLOCK=infinity` 并重启守护进程。**重启守护进程会断开 virt-manager 连接**，
先把运行中的虚拟机停掉。

验证：启动虚拟机后

```bash
grep -i 'max locked memory' /proc/$(pgrep -x qemu-system-x86_64)/limits
# Max locked memory         unlimited            unlimited            bytes
```

另外这两行是正常的，不是错误：

```
vfio-pci 0001:00:00.0: can't derive routing for PCI INT A
vfio-pci 0001:00:00.0: PCI INT A: no GSI
```

这张卡只声明 MSI-X，不声明 INTx 引脚（早期版本声明了 pin A 但背后没有 GSI 路由）。

## 加载与验证

```bash
sudo bash scripts/load.sh
sudo bash scripts/verify-m0.sh          # A1 + IOMMU group
sudo bash scripts/verify-m0.sh --vfio   # 额外验证 vfio-pci 绑定和 /dev/vfio/<group>
sudo bash scripts/unload.sh
```

## 在 virt-manager 里分配（A2）

1. `sudo bash scripts/load.sh`；
2. virt-manager 打开虚拟机 → Add Hardware → **PCI Host Device**；
3. 列表里应出现 `Display controller` / `0001:00:00.0`（或 `5356:0001`）；
4. 选中、Finish、启动虚拟机；
5. 宿主的 `/etc/libvirt/qemu/<vm>.xml` 里应出现
   `<hostdev mode='subsystem' type='pci' managed='yes'>` 加
   `<address domain='0x0001' bus='0x00' slot='0x00' function='0x0'/>`。

## 模块参数

| 参数 | 默认 | 说明 |
|---|---|---|
| `num_hosts` | 1 | 创建几个虚拟 host bridge（1–8） |
| `domain_base` | 1 | 第一个 PCI domain 号；如果和宿主已有 domain 冲突，换一个 |
| `class_code` | 0x030000 | PCI class；0x030000 = VGA 兼容显示控制器，0x038000 = 普通显示控制器（不想被固件当 VGA 初始化时用） |

```bash
sudo insmod svgpu.ko class_code=0x038000
```

## 期望的 dmesg

```
svgpu: loading 0.1.0-M0 (num_hosts=1, domain_base=1)
svgpu: software IOMMU registered (dedicated software fwnode)
svgpu: 32-bit high MMIO window at 0xd0000000-0xd000ffff
svgpu: 0001:00:00.0 display controller ready
0001:00:00.0: svgpu-iommu: fwspec attached
0001:00:00.0: svgpu-iommu: probed 0001:00:00.0
svgpu: IOMMU probe replay done
svgpu: ready (1 host bridge(s))
```

## 设计说明（为什么这么做）

1. **必须是“宿主 PCI 设备”。** virt-manager 的 PCI Host Device 列表来自
   libvirt 对 `/sys/bus/pci/devices` 的枚举，QEMU 内部设备（`-device svgpu-pci`）
   和 vfio-user 都不会出现在里面。所以只能用内核模块造一张真的 `pci_dev`。

2. **虚拟 host bridge + 自己的 `pci_ops`。** 用 `pci_alloc_host_bridge()` +
   `pci_host_probe()` 注册一个 host bridge，config space 的读写由
   `svgpu_cfg.c` 的内存镜像回答。PCI core 把设备当成真硬件扫出来，于是 lspci、
   sysfs、libvirt、VFIO 全都正常工作。这套骨架参考 OpenStack Cyborg 的
   pci-sim（见根目录 README 的参考链接）。

3. **软件 IOMMU。** VFIO 只接受“在 IOMMU group 里”的设备。虚拟设备没有
   firmware 描述的 IOMMU，所以模块注册一个 `struct iommu_ops`：`probe_device`
   只认我们 fake domain 上的设备，`device_group` 用
   `generic_device_group()` 一台设备一个组。paging domain 只把 map/unmap
   记在 xarray 里，不做真正的地址翻译——这是开发用测试桩，不是安全边界。

4. **MMIO window 不注册进 `iomem_resource`。** 先用 `allocate_resource()`
   找一块宿主上没人用的地址（避开 System RAM、固件窗口、其他设备），拿到地址
   后立刻 `release_resource()`，再把这段地址作为 bridge window 交给 PCI core。
   这样 BAR 被 claim 时 `request_mem_region()` 能成功；如果 window 本身占着
   `iomem_resource`，BAR 的申请会 -EBUSY。

5. **为什么要有自己的 fwnode。** 设备靠 fwspec（正常由固件 ACPI IORT / DT 提供）找到自己的
   IOMMU。虚拟 PCI 设备没有固件描述，所以模块自己建一个 software fwnode，IOMMU 注册在它上面，
   再把同一个 fwnode 写进每张假设备的 fwspec。设备被 PCI core 添加时 fwspec 还不存在，
   因此加载末尾会注册一个临时 IOMMU 实例，让内核把所有设备的 IOMMU probe 重放一遍，
   这次 fwspec 就指到我们的 ops 上了。不依赖「没有 fwspec 就落到 NULL-fwnode IOMMU」的兜底，
   主机上有真 IOMMU 时也不会被抢走。

6. **BAR0 没有真实内存做后备。** M0 只要求枚举，guest 没有驱动不会碰 BAR。
   等做到 M1（门铃/寄存器），大量 MMIO 访问需要被模块捕获，那时会用 VFIO
   变体驱动（`vfio-pci-core`）在核里仿真 BAR，而不是让 QEMU 直接 mmap
   物理地址——这也是 pci-sim 走的路。

## 已知限制与坑

- **Secure Boot / lockdown**：Fedora 默认开启 Secure Boot，未签名模块会被拒绝
  （`insmod: Key was rejected by service`）。测试机可以关 Secure Boot，或者
  用 `mokutil` 签名；`check-env.sh` 会检查并提示。
- **设备号是假的**：vendor 0x5356 / device 0x0001，客户机上是“未知设备”，
  这正是 A4 期望的结果。
- **BAR 地址**：每次加载可能不同（模块从空闲 MMIO 里找），不要写死在脚本里。
- **卸载前先停虚拟机**：如果 guest 正占着这张卡，`rmmod` 会把设备抽走。
- **M0 没有中断**：guest 侧不会触发 MSI-X；等 M1 的 VFIO 变体驱动。

## 下一步（M1）

- 实现 `/dev/svgpu` 字符设备 + ioctl（注册 dmabuf/memfd、收门铃、触发中断）；
- 用 `vfio-pci-core` 写 `svgpu-vfio` 变体驱动：BAR0 读写走模块里的寄存器模型，
  拒绝 mmap，门铃写通过 ring/eventfd 通知 `svgpud`；
- `svgpud`：epoll 事件循环 + Vulkan 初始化骨架；
- 客户机侧先用一个小测试程序读版本号、写门铃、等中断（Windows 驱动之前就能验证 M1）。
