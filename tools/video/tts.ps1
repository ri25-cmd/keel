param([string]$dir)
Add-Type -AssemblyName System.Speech
$s = New-Object System.Speech.Synthesis.SpeechSynthesizer
$s.SelectVoice('Microsoft David Desktop'); $s.Rate = 0
Get-ChildItem "$dir\*.txt" | ForEach-Object {
  $wav = [IO.Path]::ChangeExtension($_.FullName, '.wav')
  $s.SetOutputToWaveFile($wav); $s.Speak((Get-Content $_.FullName -Raw)); $s.SetOutputToNull()
  Write-Output $_.Name
}
