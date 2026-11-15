# 相机投影与最近表面光栅化

本页是功能导航；`op_specs/` 中的英文共同契约、族契约和逐成员规格是权威定义。本主题包含 21 个成员，状态均为 Proposed；规格成熟度与实现状态分别列示。

## 基本约定

采用像素边界坐标，中心为 `(ox+x+0.5,oy+y+0.5)`，x 向右、y 向下；图像 shape 为 `[H,W,C]`，映射分量顺序为 x、y。画布和坐标原点显式绑定。图像通道一律按 raw 数值处理，颜色与 alpha 计算由其他算子组成。

数值使用原生 FP32/FP64，不要求严格最终舍入。复制与排列保持位模式；几何有效性、图像边界与采样覆盖率分别定义。输入数值和几何域遵循工作区 unchecked 契约。详见[共同契约](op_specs/TRANSFORM_common_contract.md)、[raw 采样](op_specs/GEO_sampling_contract.md)和[投影约定](op_specs/PRJ_projection_contract.md)。

## 族目录

| 族 | 功能 | 成员 | 共同定义 |
| --- | --- | --- | --- |
| PRJ-01 | 透视相机 | [A](op_specs/PRJ-01A_project_perspective.md)、[B](op_specs/PRJ-01B_unproject_perspective.md) | [契约](op_specs/PRJ_projection_contract.md) |
| PRJ-02 | 球极相机 | [A](op_specs/PRJ-02A_project_stereographic.md)、[B](op_specs/PRJ-02B_unproject_stereographic.md) | [契约](op_specs/PRJ_projection_contract.md) |
| PRJ-03 | 等距相机 | [A](op_specs/PRJ-03A_project_equidistant.md)、[B](op_specs/PRJ-03B_unproject_equidistant.md) | [契约](op_specs/PRJ_projection_contract.md) |
| PRJ-04 | 等立体角相机 | [A](op_specs/PRJ-04A_project_equisolid.md)、[B](op_specs/PRJ-04B_unproject_equisolid.md) | [契约](op_specs/PRJ_projection_contract.md) |
| PRJ-05 | 正交鱼眼 | [A](op_specs/PRJ-05A_project_orthographic.md)、[B](op_specs/PRJ-05B_unproject_orthographic.md) | [契约](op_specs/PRJ_projection_contract.md) |
| PRJ-06 | 四系数 theta 鱼眼 | [A](op_specs/PRJ-06A_project_fisheye_theta4.md)、[B](op_specs/PRJ-06B_unproject_fisheye_theta4.md) | [契约](op_specs/PRJ_projection_contract.md) |
| PRJ-07 | 经纬、立方体、双球极球面图 | [A](op_specs/PRJ-07A_project_equirectangular.md)、[B](op_specs/PRJ-07B_unproject_equirectangular.md)、[C](op_specs/PRJ-07C_project_cubemap.md)、[D](op_specs/PRJ-07D_unproject_cubemap.md)、[E](op_specs/PRJ-07E_project_dual_stereographic.md)、[F](op_specs/PRJ-07F_unproject_dual_stereographic.md) | [契约](op_specs/PRJ_projection_contract.md) |
| PRJ-08 | 最近表面光栅化、raw resolve 与深度编码 | [A](op_specs/PRJ-08A_rasterize_nonlinear_samples.md)、[B](op_specs/PRJ-08B_resolve_raw_samples.md)、[C](op_specs/PRJ-08C_encode_radial_log_depth.md) | [契约](op_specs/PRJ-08_raster_contract.md) |

## 执行分类

本页全部成员归为 Tile。点列表按行定义结果；光栅化的每个输出样本依赖完整活动网格，不能据此推导源输入局部性。每次球面图光栅化或重投影只处理一个显式 target face。

## 逐成员入口

| ID / 功能 | 类别 / 成熟度 | 执行 | 提议 key | 实现状态 |
| --- | --- | --- | --- | --- |
| [PRJ-01A 透视投影](op_specs/PRJ-01A_project_perspective.md) | primitive / D1_draft | Tile | `transform.project_perspective` | not_implemented |
| [PRJ-01B 透视反投影](op_specs/PRJ-01B_unproject_perspective.md) | primitive / D1_draft | Tile | `transform.unproject_perspective` | not_implemented |
| [PRJ-02A 球极投影](op_specs/PRJ-02A_project_stereographic.md) | primitive / D1_draft | Tile | `transform.project_stereographic` | not_implemented |
| [PRJ-02B 球极反投影](op_specs/PRJ-02B_unproject_stereographic.md) | primitive / D1_draft | Tile | `transform.unproject_stereographic` | not_implemented |
| [PRJ-03A 等距投影](op_specs/PRJ-03A_project_equidistant.md) | primitive / D1_draft | Tile | `transform.project_equidistant` | not_implemented |
| [PRJ-03B 等距反投影](op_specs/PRJ-03B_unproject_equidistant.md) | primitive / D1_draft | Tile | `transform.unproject_equidistant` | not_implemented |
| [PRJ-04A 等立体角投影](op_specs/PRJ-04A_project_equisolid.md) | primitive / D1_draft | Tile | `transform.project_equisolid` | not_implemented |
| [PRJ-04B 等立体角反投影](op_specs/PRJ-04B_unproject_equisolid.md) | primitive / D1_draft | Tile | `transform.unproject_equisolid` | not_implemented |
| [PRJ-05A 正交鱼眼投影](op_specs/PRJ-05A_project_orthographic.md) | primitive / D1_draft | Tile | `transform.project_orthographic` | not_implemented |
| [PRJ-05B 正交鱼眼反投影](op_specs/PRJ-05B_unproject_orthographic.md) | primitive / D1_draft | Tile | `transform.unproject_orthographic` | not_implemented |
| [PRJ-06A 四系数鱼眼投影](op_specs/PRJ-06A_project_fisheye_theta4.md) | primitive / D1_draft | Tile | `transform.project_fisheye_theta4` | not_implemented |
| [PRJ-06B 四系数鱼眼反投影](op_specs/PRJ-06B_unproject_fisheye_theta4.md) | primitive / D1_draft | Tile | `transform.unproject_fisheye_theta4` | not_implemented |
| [PRJ-07A 经纬图投影](op_specs/PRJ-07A_project_equirectangular.md) | primitive / D1_draft | Tile | `transform.project_equirectangular` | not_implemented |
| [PRJ-07B 经纬图反投影](op_specs/PRJ-07B_unproject_equirectangular.md) | primitive / D1_draft | Tile | `transform.unproject_equirectangular` | not_implemented |
| [PRJ-07C 立方体投影](op_specs/PRJ-07C_project_cubemap.md) | primitive / D1_draft | Tile | `transform.project_cubemap` | not_implemented |
| [PRJ-07D 立方体反投影](op_specs/PRJ-07D_unproject_cubemap.md) | primitive / D1_draft | Tile | `transform.unproject_cubemap` | not_implemented |
| [PRJ-07E 双球极投影](op_specs/PRJ-07E_project_dual_stereographic.md) | primitive / D1_draft | Tile | `transform.project_dual_stereographic` | not_implemented |
| [PRJ-07F 双球极反投影](op_specs/PRJ-07F_unproject_dual_stereographic.md) | primitive / D1_draft | Tile | `transform.unproject_dual_stereographic` | not_implemented |
| [PRJ-08A 最近表面逐样本光栅化](op_specs/PRJ-08A_rasterize_nonlinear_samples.md) | primitive / D1_draft | Tile | `transform.rasterize_nonlinear_samples` | not_implemented |
| [PRJ-08B raw 样本平均与覆盖率](op_specs/PRJ-08B_resolve_raw_samples.md) | primitive / D1_draft | Tile | `transform.resolve_raw_samples` | not_implemented |
| [PRJ-08C 径向对数深度编码](op_specs/PRJ-08C_encode_radial_log_depth.md) | primitive / D1_draft | Tile | `transform.encode_radial_log_depth` | not_implemented |

## 相关入口

[研究来源](research-sources.md) · [数学 oracle](../../../oracle/ops/08-transform/README.md) · [几何变换](geometry.md) · [总目录](../README.md)
