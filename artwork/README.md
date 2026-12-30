# 第三方客户端图标

[高清原稿](icon.png)使用双音符、方向键和四颗按键组成掌机轮廓。图形独立生成，未使用 QQ 音乐、Nintendo Switch 或 wiliwili 的官方图标素材。

项目内已包含三种尺寸。hbmenu 与转发器共用根目录的 256 × 256 基线 JPEG，应用左上角使用 RomFS 中预先缩小的 40 × 40（掌机）或 60 × 60（底座）PNG。

如需从原稿重新导出，在仓库根目录运行以下 ImageMagick 命令。

```sh
magick artwork/icon.png -colorspace sRGB -resize 236x236 -gravity center -background white -extent 256x256 -strip -sampling-factor 4:4:4 -interlace none -quality 95 icon.jpg
magick artwork/icon.png -resize 36x36 -gravity center -background white -extent 40x40 -strip PNG24:romfs/brand.png
magick artwork/icon.png -resize 54x54 -gravity center -background white -extent 60x60 -strip PNG24:romfs/brand-hd.png
```
