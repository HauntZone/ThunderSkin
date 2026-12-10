# tests/split_gltf.ps1 -- regenerates the .gltf test fixture (out/gltf_split/) from
# the sample .glb in samples/: JSON chunk -> .gltf, bin chunk -> .bin, embedded images ->
# external texture files referenced by uri. Exercises the cgltf uri paths of
# mesh_load_glb. Run: powershell -File tests\split_gltf.ps1 (from the repo root).
# The sample name is Chinese (122_三_机), so it is resolved by wildcard: a PS 5.1 script
# read without a BOM misinterprets non-ASCII literals, and this fixture must survive
# sample swaps.
$ErrorActionPreference = 'Stop'
$glb = Get-ChildItem "$PWD\samples\*.glb" | Select-Object -First 1
if (-not $glb) { throw "no .glb found in samples/"
}
$base = $glb.BaseName
# Split into .gltf + external .bin + external image files using
# minimal string surgery (PS JSON round-trip corrupts glTF: single-element arrays
# collapse to scalars, UTF8 BOM breaks cgltf_parse).
$bytes = [IO.File]::ReadAllBytes($glb.FullName)
$jsonLen = [BitConverter]::ToUInt32($bytes, 12)
$json = [Text.Encoding]::UTF8.GetString($bytes, 20, $jsonLen)
$binOff = 20 + $jsonLen + 8
$binLen = [BitConverter]::ToUInt32($bytes, $binOff - 8)
$bin = New-Object byte[] $binLen
[Array]::Copy($bytes, $binOff, $bin, 0, $binLen)

$dst = "$PWD\out\gltf_split"
New-Item -ItemType Directory -Force -Path "$dst\textures" | Out-Null
[IO.File]::WriteAllBytes("$dst\$base.bin", $bin)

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
$json2 = $json2.Replace('"buffers":[{"byteLength":', ('"buffers":[{"uri":"' + $base + '.bin","byteLength":'))
[IO.File]::WriteAllText("$dst\$base.gltf", $json2, (New-Object Text.UTF8Encoding $false))
"gltf=$((Get-Item "$dst\$base.gltf").Length) bin=$binLen textures=$((Get-ChildItem "$dst\textures").Count) imagesRewritten=$idx"
