param([switch]$Check,[switch]$SimulateFailure,[ValidateSet('diagnose.py','performance.py')][string]$EntryScript='diagnose.py',[Parameter(ValueFromRemainingArguments=$true)][string[]]$ForwardArgs)
$ErrorActionPreference='Stop'
$env:PYTHONUTF8='1'
$root=$PSScriptRoot
$logRoot=Join-Path $root 'logs'
New-Item -ItemType Directory -Path $logRoot -Force | Out-Null
$operation=[guid]::NewGuid().ToString('N').Substring(0,10)
function Write-EnvironmentLog([string]$message,[bool]$failure=$false){
 $name=if($failure){'开发环境错误.log'}else{'开发环境运行.log'}
 $path=Join-Path $logRoot $name
 if((Test-Path -LiteralPath $path) -and (Get-Item -LiteralPath $path).Length -gt 524288){Move-Item -LiteralPath $path -Destination ($path+'.1') -Force}
 Add-Content -LiteralPath $path -Encoding UTF8 -Value ((Get-Date -Format 'yyyy-MM-dd HH:mm:ss')+' 操作='+$operation+' '+$message)
}
try {
 Write-EnvironmentLog '开始检查项目独立运行环境'
 if($SimulateFailure -or $ForwardArgs -contains '--simulate-failure'){throw '已触发开发环境检查的可控失败。'}
 $python=Join-Path $root '.venv\Scripts\python.exe'
 if(-not(Test-Path -LiteralPath $python)){throw '项目 .venv 缺失，请按 README 重建环境；不会回退到公共 Python。'}
 $entry=Join-Path $root $EntryScript
 if(-not(Test-Path -LiteralPath $entry)){throw '程序源码入口缺失。'}
 & $python -X utf8 (Join-Path $root 'check_python_environment.py') 'ctypes' (Join-Path $root '.venv') $entry
 if($LASTEXITCODE -ne 0){throw '项目解释器、依赖或源码检查失败。'}
 Write-EnvironmentLog '项目解释器、依赖和源码入口检查通过'
 if($EntryScript -eq 'performance.py' -and $Check){$ForwardArgs=@('--check')+$ForwardArgs}
 if($EntryScript -eq 'diagnose.py' -and ($Check -or $ForwardArgs -contains '--check' -or $ForwardArgs -contains '--verify-only')){Write-Output '项目开发环境检查通过。';exit 0}
 Push-Location -LiteralPath $root
 try { & $python -X utf8 $entry @ForwardArgs; $code=$LASTEXITCODE } finally {Pop-Location}
 if($code -ne 0){throw ('程序退出码：'+$code)}
 Write-EnvironmentLog '程序正常结束'
 exit 0
} catch {
 Write-EnvironmentLog $_.Exception.Message $true
 Write-Error -Message $_.Exception.Message -ErrorAction Continue
 exit 1
}
