# tests/split_gltf.ps1 -- regenerates the .gltf test fixture (out/gltf_split/) from
# samples/V-12D.glb: JSON chunk -> .gltf, bin chunk -> .bin, embedded images ->
# external texture files referenced by uri. Exercises the cgltf uri paths of
# mesh_load_glb. Run: powershell -File tests\split_gltf.ps1 (from the repo root).
# Why string surgery: PS ConvertTo-Json flattens single-element arrays and
# Set-Content -Encoding UTF8 adds a BOM -- both break cgltf_parse (docs/M0-results.md #13).
$ErrorActionPreference = 'Stop'
# Split samples/V-12D.glb into .gltf + external .bin + external image files using
# minimal string surgery (PS JSON round-trip corrupts glTF: single-element arrays
# collapse to scalars, UTF8 BOM breaks cgltf_parse).
$bytes = [IO.File]::ReadAllBytes("$PWD\samples\V-12D.glb")
$jsonLen = [BitConverter]::ToUInt32($bytes, 12)
$json = [Text.Encoding]::UTF8.GetString($bytes, 20, $jsonLen)
$binOff = 20 + $jsonLen + 8
$binLen = [BitConverter]::ToUInt32($bytes, $binOff - 8)
$bin = New-Object byte[] $binLen
[Array]::Copy($bytes, $binOff, $bin, 0, $binLen)

$dst = "$PWD\out\gltf_split"
New-Item -ItemType Directory -Force -Path "$dst\textures" | Out-Null
[IO.File]::WriteAllBytes("$dst\V-12D.bin", $bin)

$j = $json | ConvertFrom-Json
$bvs = [Collections.Generic.List[object]]$j.bufferViews

$istart = $json.IndexOf('"images":[') + '"images":['.Length
$iend = $json.IndexOf(']', $istart)
$images = $json.Substring($istart, $iend - $istart)

$sb = New-Object Text.StringBuilder
$pos = 0
$idx = 0
foreach ($mm in [regex]::Matches($images, '\{"mimeType":"([^"]+)","bufferView":(\d+)\}')) {
  [void]$sb.Append($images.Substring($pos, $mm.Index - $pos))
  $bv = $bvs[[int]$mm.Groups[2].Value]
  $off = [int]$bv.byteOffset
  $len = [int]$bv.byteLength
  $f = New-Object byte[] $len
  [Array]::Copy($bin, $off, $f, 0, $len)
  [IO.File]::WriteAllBytes("$dst\textures\image$idx.dat", $f)
  [void]$sb.Append('{"mimeType":"' + $mm.Groups[1].Value + '","uri":"textures/image' + $idx + '.dat"}')
  $pos = $mm.Index + $mm.Length
  $idx++
}
[void]$sb.Append($images.Substring($pos))
$json2 = $json.Substring(0, $istart) + $sb.ToString() + $json.Substring($iend)
$json2 = $json2.Replace('"buffers":[{"byteLength":', '"buffers":[{"uri":"V-12D.bin","byteLength":')
[IO.File]::WriteAllText("$dst\V-12D.gltf", $json2, (New-Object Text.UTF8Encoding $false))
"gltf=$((Get-Item "$dst\V-12D.gltf").Length) bin=$binLen textures=$((Get-ChildItem "$dst\textures").Count) imagesRewritten=$idx"
