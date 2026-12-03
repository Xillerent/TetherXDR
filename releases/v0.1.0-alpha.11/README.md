# alpha.11 压感候选

Windows 和 iPadOS 候选包在 candidate/。双击 [Open alpha.11 Windows.cmd](<Open alpha.11 Windows.cmd>) 可直接打开已测试的 Windows 候选，不会打开 alpha.10。最新正式入口仍指向 alpha.10。

iPadOS 现在会利用 UIKit 对估算笔压的补正。队首最多给补正额外留 8 ms；到期使用原始采样值，已经发送的位置不会重放。Windows 调试日志单独记录移动样本的压力范围，避免起笔的初始估算值干扰判断。按以下方式打开候选诊断，以便区分两端的压力问题：

- 在同一个 ZBrush 测试模型和笔刷上，先用 Stylus 连续交替轻重划两组，分别观察宽度和深度。核对“使用数位板”已开，笔刷全局设置或大小、Z 强度曲线启用了压力。
- 在 iPad 前台通过 XDR 的输入复位后再划一组，期间先不碰手指。需要时再比较切换手指后是否出现变化。
- 有线调试启动 iPad 可传 `-TetherXDR.tracePencilPressure YES`，iPad 每笔报告缓冲、已补正、超时数量；Windows 主机启用 `TETHERXDR_INPUT_TRACE=1` 时报告仅移动过程的压力范围。若 Windows 有变化而 ZBrush 没有，继续验证 ZBrush 的笔刷设置和输入 API，不调整原始压力曲线。

CI 47059420209 已通过压力缓冲、串流就绪、VideoToolbox 像素和 iPadOS 编译检查。Windows 真实 API 的独立测试窗口收到八个完整笔画，交叉加入两次触控后，每笔仍收到 143–860 / 1024 的合成压力。本测试不代表 ZBrush 已接受该候选版的真实笔压。
