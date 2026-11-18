# 几何变换、raw 重采样与液化

本页是功能导航；`op_specs/` 中的英文共同契约、族契约和逐成员规格是权威定义。本主题包含 49 个成员，状态均为 Proposed；规格成熟度与实现状态分别列示。

## 基本约定

采用像素边界坐标，中心为 `(ox+x+0.5,oy+y+0.5)`，x 向右、y 向下；图像 shape 为 `[H,W,C]`，映射分量顺序为 x、y。画布和坐标原点显式绑定。图像通道一律按 raw 数值处理，颜色与 alpha 计算由其他算子组成。

数值使用原生 FP32/FP64，不要求严格最终舍入。复制与排列保持位模式；几何有效性、图像边界与采样覆盖率分别定义。输入数值和几何域遵循工作区 unchecked 契约。详见[共同契约](op_specs/TRANSFORM_common_contract.md)、[raw 采样](op_specs/GEO_sampling_contract.md)和[投影约定](op_specs/PRJ_projection_contract.md)。

GEO-01 至 GEO-04 的图像输入端口按成员键 `values` 读取图像，可直接接收带 `valid`、`in_bounds` 的采样结果。边界值、无效填充值和仿射控制量各自绑定只含一个 Tensor 的 Result，成员名由调用方指定。

## 族目录

| 族 | 功能 | 成员 | 共同定义 |
| --- | --- | --- | --- |
| GEO-01 | 裁切、画布与 reformat | [A](op_specs/GEO-01A_crop_integer.md)、[B](op_specs/GEO-01B_pad_canvas.md)、[C](op_specs/GEO-01C_reformat_canvas.md) | [契约](op_specs/GEO_sampling_contract.md) |
| GEO-02 | 无重建的空间排列 | [A](op_specs/GEO-02A_flip_axes.md)、[B](op_specs/GEO-02B_transpose_xy.md)、[C](op_specs/GEO-02C_rotate_quarter_turns.md) | [契约](op_specs/TRANSFORM_common_contract.md) |
| GEO-03 | 最近邻、可分离核和面积缩放 | [A](op_specs/GEO-03A_resize_nearest.md)、[B](op_specs/GEO-03B_resize_separable.md)、[C](op_specs/GEO-03C_resize_area.md) | [契约](op_specs/GEO_sampling_contract.md) |
| GEO-04 | 仿射矩阵、映射与组合 | [A](op_specs/GEO-04A_make_affine_map.md)、[B](op_specs/GEO-04B_build_affine_matrix.md)、[C](op_specs/GEO-04C_warp_affine.md) | [契约](op_specs/TRANSFORM_common_contract.md) |
| GEO-05 | 单应与四点透视 | [A](op_specs/GEO-05A_make_homography_map.md)、[B](op_specs/GEO-05B_solve_corner_pin.md)、[C](op_specs/GEO-05C_warp_corner_pin.md) | [契约](op_specs/TRANSFORM_common_contract.md) |
| GEO-06 | raw remap 与归一化 ST 解码 | [A](op_specs/GEO-06A_remap_nearest_raw.md)、[B](op_specs/GEO-06B_remap_filtered_raw.md)、[D](op_specs/GEO-06D_decode_normalized_st.md) | [契约](op_specs/GEO_sampling_contract.md) |
| GEO-07 | 位移解码与绝对映射转换 | [A](op_specs/GEO-07A_decode_displacement.md)、[B](op_specs/GEO-07B_displacement_to_map.md)、[C](op_specs/GEO-07C_map_to_displacement.md) | [契约](op_specs/TRANSFORM_common_contract.md) |
| GEO-08 | 映射的有序合成 | [A](op_specs/GEO-08A_compose_maps.md) | [契约](op_specs/GEO_warp_contract.md) |
| GEO-09 | 完整定义域上的唯一逆 | [A](op_specs/GEO-09A_invert_triangulated_map.md)、[B](op_specs/GEO-09B_invert_bilinear_map.md) | [契约](op_specs/GEO_warp_contract.md) |
| GEO-10 | 控制网格、FFD、TPS、MLS | [A](op_specs/GEO-10A_make_bilinear_grid_map.md)、[B](op_specs/GEO-10B_make_bspline_ffd_map.md)、[C](op_specs/GEO-10C_make_tps_map.md)、[D](op_specs/GEO-10D_make_mls_affine_map.md)、[E](op_specs/GEO-10E_make_mls_similarity_map.md)、[F](op_specs/GEO-10F_make_mls_rigid_map.md) | [契约](op_specs/GEO_warp_contract.md) |
| GEO-11 | 单笔液化与有序笔触 | [A](op_specs/GEO-11A_liquify_push.md)、[B](op_specs/GEO-11B_liquify_twirl.md)、[C](op_specs/GEO-11C_liquify_pucker.md)、[D](op_specs/GEO-11D_liquify_bloat.md)、[E](op_specs/GEO-11E_liquify_reconstruct.md)、[F](op_specs/GEO-11F_liquify_ordered_stamps.md) | [契约](op_specs/GEO_warp_contract.md) |
| GEO-12 | 极坐标与对数极坐标 | [A](op_specs/GEO-12A_make_polar_map.md)、[B](op_specs/GEO-12B_make_unpolar_map.md)、[C](op_specs/GEO-12C_make_logpolar_map.md)、[D](op_specs/GEO-12D_make_unlogpolar_map.md) | [契约](op_specs/GEO-12_polar_contract.md) |
| GEO-13 | Brown 畸变与镜头采样图 | [A](op_specs/GEO-13A_distort_brown_points.md)、[B](op_specs/GEO-13B_undistort_brown_points.md)、[C](op_specs/GEO-13C_make_lens_map.md) | [契约](op_specs/GEO-13_lens_contract.md) |
| GEO-14 | 相机重投影与球面图跨缝采样 | [A](op_specs/GEO-14A_make_reprojection_map.md)、[B](op_specs/GEO-14B_sample_chart_seam.md) | [契约](op_specs/PRJ_projection_contract.md) |
| GEO-15 | mip、显式 LOD、EWA 与 Jacobian | [A](op_specs/GEO-15A_build_box_mip_pyramid.md)、[B](op_specs/GEO-15B_sample_mip_trilinear.md)、[C](op_specs/GEO-15C_sample_ewa_gaussian.md)、[D](op_specs/GEO-15D_estimate_map_jacobian.md) | [契约](op_specs/GEO-15_footprint_contract.md) |

## 执行分类

Tile 表示可按输出区域定义结果，数学依赖仍可能覆盖完整源图或控制点集合。GEO-09A/B 与 GEO-10C 的输出可分 Tile，但有全局输入依赖；GEO-04B、GEO-05B 产出小矩阵，归为 Whole。GEO-01C、04C、05C、11F、13C 是 workflow。其余成员归为 Tile，具体支持集见英文 Behavior。

## 逐成员入口

| ID / 功能 | 类别 / 成熟度 | 执行 | 算子 key | 实现状态 |
| --- | --- | --- | --- | --- |
| [GEO-01A 整数裁切](op_specs/GEO-01A_crop_integer.md) | primitive / D1_draft | Tile | `transform.crop_integer` | implemented |
| [GEO-01B 画布扩展与整数边界](op_specs/GEO-01B_pad_canvas.md) | primitive / D1_draft | Tile | `transform.pad_canvas` | implemented |
| [GEO-01C fit／fill／stretch 组合](op_specs/GEO-01C_reformat_canvas.md) | workflow / D1_draft | Workflow | — | implemented_public_authoring_helper |
| [GEO-02A 水平／垂直翻转](op_specs/GEO-02A_flip_axes.md) | primitive / D1_draft | Tile | `transform.flip_axes` | implemented |
| [GEO-02B 空间轴转置](op_specs/GEO-02B_transpose_xy.md) | primitive / D1_draft | Tile | `transform.transpose_xy` | implemented |
| [GEO-02C 整数 90° 旋转](op_specs/GEO-02C_rotate_quarter_turns.md) | primitive / D1_draft | Tile | `transform.rotate_quarter_turns` | implemented |
| [GEO-03A 最近邻缩放](op_specs/GEO-03A_resize_nearest.md) | primitive / D1_draft | Tile | `transform.resize_nearest` | implemented |
| [GEO-03B 可分离核缩放](op_specs/GEO-03B_resize_separable.md) | primitive / D1_draft | Tile | `transform.resize_separable` | implemented |
| [GEO-03C 面积积分缩放](op_specs/GEO-03C_resize_area.md) | primitive / D1_draft | Tile | `transform.resize_area` | implemented |
| [GEO-04A 仿射采样映射](op_specs/GEO-04A_make_affine_map.md) | primitive / D1_draft | Tile | `transform.make_affine_map` | implemented |
| [GEO-04B 仿射矩阵构造](op_specs/GEO-04B_build_affine_matrix.md) | primitive / D1_draft | Whole | `transform.build_affine_matrix` | implemented |
| [GEO-04C 仿射变换组合](op_specs/GEO-04C_warp_affine.md) | workflow / D1_draft | Workflow | — | implemented_public_authoring_helper |
| [GEO-05A 单应采样映射](op_specs/GEO-05A_make_homography_map.md) | primitive / D1_draft | Tile | `transform.make_homography_map` | not_implemented |
| [GEO-05B 四点 corner pin 求解](op_specs/GEO-05B_solve_corner_pin.md) | primitive / D1_draft | Whole | `transform.solve_corner_pin` | not_implemented |
| [GEO-05C 四点透视变换组合](op_specs/GEO-05C_warp_corner_pin.md) | workflow / D1_draft | Workflow | — | not_implemented |
| [GEO-06A 最近邻 raw remap](op_specs/GEO-06A_remap_nearest_raw.md) | primitive / D1_draft | Tile | `transform.remap_nearest_raw` | implemented |
| [GEO-06B 滤波 raw remap](op_specs/GEO-06B_remap_filtered_raw.md) | primitive / D1_draft | Tile | `transform.remap_filtered_raw` | implemented |
| [GEO-06D 归一化 ST 解码](op_specs/GEO-06D_decode_normalized_st.md) | primitive / D1_draft | Tile | `transform.decode_normalized_st` | not_implemented |
| [GEO-07A 位移编码解码](op_specs/GEO-07A_decode_displacement.md) | primitive / D1_draft | Tile | `transform.decode_displacement` | not_implemented |
| [GEO-07B 位移转绝对映射](op_specs/GEO-07B_displacement_to_map.md) | primitive / D1_draft | Tile | `transform.displacement_to_map` | not_implemented |
| [GEO-07C 绝对映射转位移](op_specs/GEO-07C_map_to_displacement.md) | primitive / D1_draft | Tile | `transform.map_to_displacement` | not_implemented |
| [GEO-08A 映射合成](op_specs/GEO-08A_compose_maps.md) | primitive / D1_draft | Tile | `transform.compose_maps` | not_implemented |
| [GEO-09A 三角片映射求逆](op_specs/GEO-09A_invert_triangulated_map.md) | primitive / D1_draft | Tile（全局输入） | `transform.invert_triangulated_map` | not_implemented |
| [GEO-09B 双线性映射求逆](op_specs/GEO-09B_invert_bilinear_map.md) | primitive / D1_draft | Tile（全局输入） | `transform.invert_bilinear_map` | not_implemented |
| [GEO-10A 双线性控制网格](op_specs/GEO-10A_make_bilinear_grid_map.md) | primitive / D1_draft | Tile | `transform.make_bilinear_grid_map` | not_implemented |
| [GEO-10B 三次 B-spline FFD](op_specs/GEO-10B_make_bspline_ffd_map.md) | primitive / D1_draft | Tile | `transform.make_bspline_ffd_map` | not_implemented |
| [GEO-10C 薄板样条 TPS](op_specs/GEO-10C_make_tps_map.md) | primitive / D1_draft | Tile（全局输入） | `transform.make_tps_map` | not_implemented |
| [GEO-10D 仿射 MLS](op_specs/GEO-10D_make_mls_affine_map.md) | primitive / D1_draft | Tile | `transform.make_mls_affine_map` | not_implemented |
| [GEO-10E 相似变换 MLS](op_specs/GEO-10E_make_mls_similarity_map.md) | primitive / D1_draft | Tile | `transform.make_mls_similarity_map` | not_implemented |
| [GEO-10F 刚性 MLS](op_specs/GEO-10F_make_mls_rigid_map.md) | primitive / D1_draft | Tile | `transform.make_mls_rigid_map` | not_implemented |
| [GEO-11A 推移液化](op_specs/GEO-11A_liquify_push.md) | primitive / D1_draft | Tile | `transform.liquify_push` | not_implemented |
| [GEO-11B 旋涡液化](op_specs/GEO-11B_liquify_twirl.md) | primitive / D1_draft | Tile | `transform.liquify_twirl` | not_implemented |
| [GEO-11C 收缩液化](op_specs/GEO-11C_liquify_pucker.md) | primitive / D1_draft | Tile | `transform.liquify_pucker` | not_implemented |
| [GEO-11D 膨胀液化](op_specs/GEO-11D_liquify_bloat.md) | primitive / D1_draft | Tile | `transform.liquify_bloat` | not_implemented |
| [GEO-11E 向参考映射重建](op_specs/GEO-11E_liquify_reconstruct.md) | primitive / D1_draft | Tile | `transform.liquify_reconstruct` | not_implemented |
| [GEO-11F 有序液化笔触组合](op_specs/GEO-11F_liquify_ordered_stamps.md) | workflow / D1_draft | Workflow | — | not_implemented |
| [GEO-12A 极坐标展开映射](op_specs/GEO-12A_make_polar_map.md) | primitive / D1_draft | Tile | `transform.make_polar_map` | not_implemented |
| [GEO-12B 极坐标还原映射](op_specs/GEO-12B_make_unpolar_map.md) | primitive / D1_draft | Tile | `transform.make_unpolar_map` | not_implemented |
| [GEO-12C 对数极坐标展开映射](op_specs/GEO-12C_make_logpolar_map.md) | primitive / D1_draft | Tile | `transform.make_logpolar_map` | not_implemented |
| [GEO-12D 对数极坐标还原映射](op_specs/GEO-12D_make_unlogpolar_map.md) | primitive / D1_draft | Tile | `transform.make_unlogpolar_map` | not_implemented |
| [GEO-13A Brown 正向畸变](op_specs/GEO-13A_distort_brown_points.md) | primitive / D1_draft | Tile | `transform.distort_brown_points` | not_implemented |
| [GEO-13B Brown 唯一逆畸变](op_specs/GEO-13B_undistort_brown_points.md) | primitive / D1_draft | Tile | `transform.undistort_brown_points` | not_implemented |
| [GEO-13C 镜头采样映射组合](op_specs/GEO-13C_make_lens_map.md) | workflow / D1_draft | Workflow | — | not_implemented |
| [GEO-14A 相机旋转重投影映射](op_specs/GEO-14A_make_reprojection_map.md) | primitive / D1_draft | Tile | `transform.make_reprojection_map` | not_implemented |
| [GEO-14B 球面图跨缝 raw 采样](op_specs/GEO-14B_sample_chart_seam.md) | primitive / D1_draft | Tile | `transform.sample_chart_seam` | not_implemented |
| [GEO-15A raw box mip 金字塔](op_specs/GEO-15A_build_box_mip_pyramid.md) | primitive / D1_draft | Tile | `transform.build_box_mip_pyramid` | not_implemented |
| [GEO-15B 显式 LOD 三线性采样](op_specs/GEO-15B_sample_mip_trilinear.md) | primitive / D1_draft | Tile | `transform.sample_mip_trilinear` | not_implemented |
| [GEO-15C Gaussian EWA 椭圆采样](op_specs/GEO-15C_sample_ewa_gaussian.md) | primitive / D1_draft | Tile | `transform.sample_ewa_gaussian` | implemented |
| [GEO-15D 映射 Jacobian 差分](op_specs/GEO-15D_estimate_map_jacobian.md) | primitive / D1_draft | Tile | `transform.estimate_map_jacobian` | not_implemented |

## 相关入口

GEO-06 的原生目录包含 A、B、D；颜色与 alpha 处理在外部组合。既有 `image.stmap` 接口的当前行为见[内核依赖采样说明](../../kernel-architecture/Dependency-Sampling.md)，不代表此处提议的 raw 成员已经注册。

[研究来源](research-sources.md) · [数学 oracle](../../../oracle/ops/08-transform/README.md) · [相机投影](projections.md) · [总目录](../README.md)
