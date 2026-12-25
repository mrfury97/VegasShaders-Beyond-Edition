$ErrorActionPreference = 'Stop'
py -3.10 -I "$PSScriptRoot\bench_canary.py" @args
exit $LASTEXITCODE
