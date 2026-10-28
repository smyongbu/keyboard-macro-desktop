param([Parameter(Mandatory=$true)][string]$Path,[switch]$Installer)
$ErrorActionPreference='Stop'
if($Installer){
 $signature=Get-AuthenticodeSignature -LiteralPath $Path
 if($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notlike '*Microsoft Corporation*'){
  throw '微软安装程序签名校验失败。'
 }
 Write-Output '微软签名校验通过。'
}else{
 (Get-Item -LiteralPath $Path).VersionInfo | Select-Object FileVersion,ProductVersion | ConvertTo-Json -Compress
}
