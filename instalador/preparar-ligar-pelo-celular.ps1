# Base Gamer — prepara o Windows para o PC ser ligado pelo celular (Wake-on-LAN).
# Roda como administrador (pelo instalador ou pelo botão PREPARAR na aba LIGAR O PC).
# Só mexe nas placas de rede com cabo; a internet do PC cai por alguns segundos enquanto a placa reinicia.
# A parte da BIOS da placa-mãe não dá para fazer pelo Windows: o programa do PC mostra o passo a passo.

$ErrorActionPreference = 'SilentlyContinue'
$log = Join-Path $env:ProgramData 'BaseGamer-ligar-pelo-celular.log'
"$(Get-Date) preparando" | Out-File $log -Encoding utf8

$skip = 'Virtual|VPN|Radmin|Hyper-V|VMware|VirtualBox|TAP|Tunnel|TunnelBear|Loopback|Bluetooth|WAN Miniport|ZeroTier|Tailscale'
$nics = Get-NetAdapter -Physical | Where-Object { $_.MediaType -eq '802.3' -and $_.InterfaceDescription -notmatch $skip }

foreach ($n in $nics) {
    "placa: $($n.InterfaceDescription)" | Out-File $log -Append -Encoding utf8

    # "Permitir que este dispositivo ative o computador" + "só com pacote mágico"
    Set-NetAdapterPowerManagement -Name $n.Name -WakeOnMagicPacket Enabled -WakeOnPattern Disabled -NoRestart
    powercfg /deviceenablewake "$($n.InterfaceDescription)" | Out-Null

    # Opções avançadas (nomes padrão do Windows e os mais comuns de Realtek/Intel/Killer).
    $props = [ordered]@{
        '*WakeOnMagicPacket'     = '1'  # acordar com pacote mágico
        'S5WakeOnLan'            = '1'  # acordar também com o PC desligado (Realtek)
        '*NSOffload'             = '1'  # responder na rede IPv6 dormindo (ligar de fora de casa)
        '*ARPOffload'            = '1'  # responder na rede IPv4 dormindo
        '*EEE'                   = '0'  # economias que desligam a placa durante a suspensão
        'EEELinkAdvertisement'   = '0'
        'AdvancedEEE'            = '0'
        'EnableGreenEthernet'    = '0'
        'GigaLite'               = '0'
        'PowerSavingMode'        = '0'
        'AutoDisableGigabit'     = '0'
        'ReduceSpeedOnPowerDown' = '0'
        'ULPMode'                = '0'
        'EnablePME'              = '1'
    }
    foreach ($k in $props.Keys) {
        if (Get-NetAdapterAdvancedProperty -Name $n.Name -RegistryKeyword $k) {
            Set-NetAdapterAdvancedProperty -Name $n.Name -RegistryKeyword $k -RegistryValue $props[$k] -NoRestart
            "  $k = $($props[$k])" | Out-File $log -Append -Encoding utf8
        }
    }
    Restart-NetAdapter -Name $n.Name -Confirm:$false
}

if (-not $nics) { "nenhuma placa com cabo encontrada" | Out-File $log -Append -Encoding utf8 }
"$(Get-Date) pronto" | Out-File $log -Append -Encoding utf8
exit 0
