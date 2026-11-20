# slave/ — 客户机侧 Windows 驱动（尚未开始）

这里放配套的 WDDM 驱动，跑在 Windows 客户机里：

- `svgpu.sys`：KMD，负责 PnP、BAR 映射、MSI-X、WDDM 2.x、VidPN（虚拟显示器）
- `svgpu_umd.dll`：UMD，首版 D3D11 子集，把 D3D 调用编码成设备命令流（C 手写 COM vtable，不引入 C++）
- `.inf` / 测试签名脚本

先等 `master/` 的 M1（BAR0 寄存器、门铃、MSI-X、`/dev/svgpu`）有了可对话的设备模型，再开始写驱动骨架。

构建：Windows 开发 VM 上 `tools/build.bat`（需要 VS 2026 + WDK + SDK，见 `docs/DEV_ENV.md`）。
