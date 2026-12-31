# 离线识别模型来源

本次测试使用 RapidAI/RapidOCR v3.10.0 的八个 ONNX 文件。下表链接固定至该版本。每个文件的 SHA-256 已与 [RapidOCR 模型配置](https://github.com/RapidAI/RapidOCR/blob/v3.10.0/python/rapidocr/default_models.yaml) 及 [ModelScope 文件清单](https://www.modelscope.cn/api/v1/models/RapidAI/RapidOCR/repo/files?Revision=v3.10.0&Recursive=true) 核对。字节数与 ModelScope 一致。

[模型卡](https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/README.md) 和 [RapidOCR v3.10.0 说明](https://github.com/RapidAI/RapidOCR/blob/v3.10.0/README.md) 标注 Apache License 2.0。模型来自官方 PaddleOCR，原始权重版权归 Baidu 和相应的 PaddleOCR 权利人所有。RapidOCR 负责 ONNX 转换与托管。Co-op Tools 分发下载原件，无权重改动。分发不表示上游对 Co-op Tools 的认可或担保。

表格末列表示 [v3.10.0 专项声明第六节](https://github.com/RapidAI/RapidOCR/blob/v3.10.0/python/MODEL_LICENSES.md) 是否列出该文件。该节仅列明三项。[v3.10.1 的模型声明](https://github.com/RapidAI/RapidOCR/blob/v3.10.1/python/MODEL_LICENSES.md) 随后将范围明确为注册表内的模型。逐项比对 [v3.10.1 注册表](https://github.com/RapidAI/RapidOCR/blob/v3.10.1/python/rapidocr/default_models.yaml)，八个文件的 SHA-256 均有相同记录。增强包仍使用 v3.10.0 下载的文件。

| 文件 | 字节数 | SHA-256 | 第六节 |
|---|---:|---|---|
| [arabic_PP-OCRv5_rec_mobile.onnx](https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv5/rec/arabic_PP-OCRv5_rec_mobile.onnx) | 8,023,828 | `c1192e632d0baa9146ae5b756a0e635e3dc63c1733737ebfd1629e87144e9295` | 未列明 |
| [ch_ppocr_mobile_v2.0_cls_mobile.onnx](https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv4/cls/ch_ppocr_mobile_v2.0_cls_mobile.onnx) | 585,532 | `e47acedf663230f8863ff1ab0e64dd2d82b838fceb5957146dab185a89d6215c` | 列明 |
| [cyrillic_PP-OCRv5_rec_mobile.onnx](https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv5/rec/cyrillic_PP-OCRv5_rec_mobile.onnx) | 8,074,092 | `90f761b4bfcce0c8c561c0cb5c887b0971d3ec01c32164bdf7374a35b0982711` | 未列明 |
| [korean_PP-OCRv5_rec_mobile.onnx](https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv5/rec/korean_PP-OCRv5_rec_mobile.onnx) | 13,488,748 | `cd6e2ea50f6943ca7271eb8c56a877a5a90720b7047fe9c41a2e541a25773c9b` | 未列明 |
| [PP-OCRv6_det_small.onnx](https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv6/det/PP-OCRv6_det_small.onnx) | 9,929,594 | `090f04abcd9d9a7498bc4ebf677e4cb9bdce1fe4197ddb7e529f1ef44e1ff94f` | 列明 |
| [PP-OCRv6_rec_medium.onnx](https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv6/rec/PP-OCRv6_rec_medium.onnx) | 76,629,984 | `eef444829dbbe18d7fea59a3f6eb75647518d2b3a9568d27c92e42940204894b` | 未列明 |
| [PP-OCRv6_rec_small.onnx](https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv6/rec/PP-OCRv6_rec_small.onnx) | 21,234,383 | `6f327246b50388f3c176ae304bd95767ea6dc0c9ae92153ef8cbe210b3c14884` | 列明 |
| [th_PP-OCRv5_rec_mobile.onnx](https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv5/rec/th_PP-OCRv5_rec_mobile.onnx) | 7,915,294 | `de541dd83161c241ff426f7ecfd602a0ba77d686cf3ab9a6c255ea82fd08006e` | 未列明 |

RapidOCR 项目的[原始许可](https://github.com/RapidAI/RapidOCR/blob/v3.10.0/LICENSE)已[按原始字节归档](third_party/notices/3e0af25fdd06aa9586ae97adb00ea927ebe5a3805ac77d2d3a81ce5f55693333.txt)。[PaddleOCR 项目](https://github.com/PaddlePaddle/PaddleOCR)相关资料请从上面的模型声明追溯。

## 随附的许可与署名

- [PaddleOCR 许可和版权声明](third_party/notices/3840c5c0c61c294264d2dd77b8777be6ddd90121ef4e0e64abcd22edea581d6e.txt)（[上游原文](https://github.com/PaddlePaddle/PaddleOCR/blob/main/LICENSE)）。Copyright (c) 2016 PaddlePaddle Authors. All Rights Reserved.
- [RapidOCR v3.10.0 模型声明](third_party/notices/c5fd0e8603d3df743355b546121e6fe0f4ef8ff455c5a85c1681fd3ae520e153.txt) 和 [v3.10.1 补充说明](third_party/notices/7eb62bd5765467f8b6f1b610054b414c0e21cb9e32b1b70fb487b13363e6798a.txt)。前者对应下载版本，后者记录相同字节模型的后续署名说明。
- 对照固定版本的 ModelScope 递归文件清单，共 396 个记录，在 `onnx/` 下未检出单独的模型 NOTICE、COPYRIGHT 或 LICENSE。v3.10.1 的说明也记录当时未发现额外模型专属 NOTICE。若日后更新模型，应重新核对该版本的清单和署名。

## 安装可选模型

退出 Co-op Tools，将 `Co-op-Tools-v0.1.0-ocr-models-addon.zip` 解压到便携版根目录，确认八个 ONNX 文件直接位于 `CoopTools.exe` 旁的 `models\` 文件夹内。不要再嵌套一层 `models`。不安装增强包也可用 Windows 的本地识别引擎，语种取决于系统已安装的 OCR 语言。

模型权重不包含在源码包中。表中摘要对应原始下载文件，运行中用于 WinML 兼容的内存副本不改变磁盘文件。
