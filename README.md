# 王国之泪 PC 版 · 地图任意点传送

在游戏地图选择位置，按画面提示打开「传送到此处」并确认。适用于地表、天空和地底。传送键提示读取游戏当前映射。遇到高度缺失时，会尝试读取导航网格，或提示附近落点和标点上空选项。部分没有碰撞地形的位置会触发返回出发点。

## 安装

需要 Windows x64、已完成本地编译的 TotK PC Recomp `0.5.0+afae80c9` 和游戏 `1.2.1`。安装时会从固定版本的上游仓库读取 runtime 源码，并用你本机的编译缓存链接。首次启动前，安装器会从 `totk.ini` 指定的现有存档目录复制一份独立存档。

在 PowerShell 中进入本仓库，修改游戏安装路径后执行。

```powershell
$game = 'D:\GAME\TotK-Recomp-1.2.1'
& "$game\build-kit\python\python.exe" .\install.py $game
& "$game\Start-totk-map-travel.cmd"
```

每个模组有独立的可执行程序和启动入口。运行所需的游戏资料由安装器从玩家本机读取。

基于 [TotK PC Recomp](https://github.com/valentderah/totk-pc-recomp/tree/afae80c908ab9fc9cdbafa9ed5295c946d80aa21) 的 Windows 构建缓存。

## 相关模组

[装备耐久编辑](https://github.com/handsomemartin2005/totk-shrine-no-durability-loss-or-item-consumption) · [装备追踪](https://github.com/handsomemartin2005/totk-equipment-tracker)
