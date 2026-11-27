# F101S3 4.3 英寸 V2

## 屏幕选型与采购

本板使用**鱼鹰光电（OSPTEK）4.3 英寸 in-cell 触摸屏**。原厂产品参考型号为 YDP430BT009-V1，硬件配套规格为 ST7102 双通道 MIPI DSI、ST7123 电容触摸和原生 480×800。采购时按原理图核对模组排线的针脚和接触面方向。

[淘宝购买链接](https://item.taobao.com/item.htm?abbucket=14&id=1017729638023) · [鱼鹰光电产品页](https://yuyinglcd.com/ch/products/1/4/549)

<img src="images/osptek-43-incell.png" width="380" alt="鱼鹰光电 4.3 英寸 in-cell 触摸屏正面及 FPC 排线">

模组产品图来自[鱼鹰光电产品页](https://yuyinglcd.com/ch/products/1/4/549)。

## 设计与制造资料

- [Altium PCB](altium/F101S3_KSDIY_V2.PcbDoc)为可编辑的板图，配套元件库位于 altium/Lib。
- [原理图 PDF](schematic.pdf)可直接预览。
- [Gerber 和钻孔](manufacturing/F101S3_KSDIY_V2_Gerber_Drill_20261117.zip)于 2026-11-17 导出。PCB 源文件的 SHA-256 与该次制造验证清单一致。
- [贴装 BOM 与坐标](manufacturing/assembly)和[立创采购清单](manufacturing/purchase)分别用于贴装及备料。[导出说明](manufacturing/export-notes.txt)记录原点、中心点选取和未匹配料号。
- [机械文件](mechanical)包含整板 STEP、外壳和按键 STL。

PCB 外形约 66.2 × 73.25 mm，双层。下单前请核对 BOM 中的 NC 和空料号。导出一致性核验涵盖文件、位号和对应 PCB 版本，DRC 与装配适配仍以当前板的审查为准。
