// 串口调试：电脑通过 USB 发命令，模拟点击、导出屏幕画面（不用盯着真机也能检查界面）。
// 命令（每行一条）：tap X Y / swipe -1|1 / drag X0 Y0 X1 Y1 [步数] / shot / home / imu / kvdel KEY
// 往 SD 卡写文件：put 路径 → 若干行 w 十六进制 → end；删文件：rm 路径；列目录：ls 路径
#pragma once

namespace dbg {

void init();
// 处理串口收到的命令；收到 tap 时返回 true 并给出坐标
bool poll(int& x, int& y);
// 收到 swipe 命令时返回方向（读一次就清掉），没有返回 0
int swipe();
// 模拟按住拖动（drag X0 Y0 X1 Y1 [步数]，锁屏滑块用）：进行中返回 true，每调一次走一步；
// pressed = false 那一帧是松手
bool dragSample(int& x, int& y, bool& pressed);
// 页面切换后打印标记，方便电脑端脚本同步
void pageShown(const char* name);

}  // namespace dbg
