# 字库来源与生成

项目里的两份 LVGL 字库使用 **Noto Sans SC Regular 2.002**，OpenType PostScript 名为 `NotoSansSC-Regular`。字体内嵌版权声明为 Adobe 2014–2020，采用 SIL OFL 1.1。字库使用项目自己的符号名。 [上游字体归档](https://github.com/notofonts/noto-cjk/tree/v20201206-cjk) · [本项目 OFL 声明](../NotoSansSC-OFL.txt)

| 生成文件 | 参数 | 实际字形 |
| --- | --- | --- |
| [main/ui_font.c](../main/ui_font.c) | 18 px，4 bpp。菜单和固定界面文案。 | 319 |
| [main/wifi_name_font.c](../main/wifi_name_font.c) | 15 px，4 bpp。Wi-Fi 名称、聊天字幕等动态文案。 | 7,540 |

两份字体均以 LVGL C 格式输出，使用 `--no-compress`。完整 Unicode 范围与符号列表保存在各文件开头的 `Opts:` 行。

## 复现

下载 [NotoSansSC-Regular.otf](https://raw.githubusercontent.com/notofonts/noto-cjk/v20201206-cjk/NotoSansSC-Regular.otf)，放到项目的 `.local` 目录下。公开归档文件的 SHA-256 为 `04da2dac7dc3960fad1046d75b9a61ee30ecf3de8dd3b71a7860fbb99492ac21`。已有本机 OTF 若同为 2.002，也可通过下面的正文比较确认是否等效。

在项目根目录，用 Node.js 和 [lv_font_conv](https://github.com/lvgl/lv_font_conv) **1.5.3** 生成到临时目录。以下为 PowerShell 命令。直接调用 Node.js 可以完整传递较长的 Unicode 字符列表。

```powershell
npm install --prefix .local/font-tools lv_font_conv@1.5.3
New-Item -ItemType Directory -Force .local/font-output | Out-Null
$converter = '.local/font-tools/node_modules/lv_font_conv/lv_font_conv.js'
$font = '.local/NotoSansSC-Regular.otf'

foreach ($file in 'ui_font.c', 'wifi_name_font.c') {
    $source = Get-Content -Raw -Encoding utf8 "main/$file"
    $options = [regex]::Match($source, '(?m)^ \* Opts: --font \S+ (.+) -o .+\r?$').Groups[1].Value
    if (!$options) { throw "Missing font options in $file" }
    $argv = foreach ($option in ($options -split ' (?=--)')) {
        $option -split ' ', 2
    }
    $output = ".local/font-output/$file"
    node $converter --font $font @argv -o $output
    if ($LASTEXITCODE) { throw "Font conversion failed for $file" }

    $generated = Get-Content -Raw -Encoding utf8 $output
    $stripHeader = '(?s)\A/\*.*?\*/\r?\n'
    $oldBody = ($source -replace $stripHeader, '') -replace '\r\n', "`n"
    $newBody = ($generated -replace $stripHeader, '') -replace '\r\n', "`n"
    if ($oldBody -cne $newBody) { throw "Generated body differs for $file" }
    Write-Output "$file matches"
}
```

公开归档 OTF 和本机曾用 OTF 的文件哈希不同，但使用上述参数生成时，两者都与仓库现有字库的 C 正文完全一致。对比覆盖字形位图、映射、字距表与字库结构，仅忽略文件顶部的生成注释和换行格式。
