; Instalador do Base Gamer (programa do PC).
; Uso normal:        makensis BaseGamer.nsi            -> "Instalar Base Gamer X.exe"
; Para assinar tudo (GitHub Actions + SignPath):
;   1) makensis /DINNER BaseGamer.nsi   -> gera-desinstalador.exe; rodar ele cria "Desinstalar Base Gamer.exe"
;   2) assinar BaseGamerHost.exe e "Desinstalar Base Gamer.exe"
;   3) makensis /DPREBUILT_UNINST BaseGamer.nsi        -> instalador com o desinstalador já assinado
;   4) assinar o instalador
Unicode true
SetCompressor /SOLID lzma
RequestExecutionLevel admin
ManifestDPIAware true

!define APPNAME "Base Gamer"
!define VERSION "1.6"
!define EXE "BaseGamerHost.exe"
!define UNINSTKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\BaseGamer"
!define VIGEM "ViGEmBus_1.22.0_x64_x86_arm64.exe"
!define DISPLAYCLASS "4D36E968-E325-11CE-BFC1-08002BE10318"

Name "${APPNAME} ${VERSION}"
!ifdef INNER
  ; Só para gerar o desinstalador (que depois é assinado separado).
  OutFile "gera-desinstalador.exe"
!else
  OutFile "Instalar Base Gamer ${VERSION}.exe"
!endif
InstallDir "$PROGRAMFILES64\Base Gamer"
InstallDirRegKey HKLM "${UNINSTKEY}" "InstallLocation"
BrandingText "Base Gamer ${VERSION}"

VIProductVersion "1.6.0.0"
VIAddVersionKey /LANG=0 "ProductName" "Base Gamer"
VIAddVersionKey /LANG=0 "FileDescription" "Instalador do Base Gamer"
VIAddVersionKey /LANG=0 "FileVersion" "1.6.0"
VIAddVersionKey /LANG=0 "ProductVersion" "1.6.0"
VIAddVersionKey /LANG=0 "CompanyName" "Base Gamer"
VIAddVersionKey /LANG=0 "LegalCopyright" "Base Gamer"

!include "MUI2.nsh"
!include "x64.nsh"
!include "LogicLib.nsh"

!define MUI_ICON "basegamer.ico"
!define MUI_UNICON "basegamer.ico"
!define MUI_ABORTWARNING
; Descrição embaixo da lista: a lista fica com a largura toda e os nomes não cortam.
!define MUI_COMPONENTSPAGE_SMALLDESC
!define MUI_WELCOMEPAGE_TITLE "Base Gamer ${VERSION}"
!define MUI_WELCOMEPAGE_TEXT "Jogue os jogos do seu PC no celular, em casa ou fora dela.$\r$\n$\r$\nO instalador vai colocar o programa do PC, o driver do controle virtual (para os jogos verem um controle de Xbox), a tela virtual (para jogar com o monitor desligado) e liberar o Base Gamer no firewall do Windows.$\r$\n$\r$\nDepois, instale o app Base Gamer no celular e leia o QR code que aparece no PC.$\r$\n$\r$\nPrivacidade: o Base Gamer não coleta dados. Para jogar fora de casa, ele usa o ntfy.sh e servidores STUN do Google e da Cloudflare só para o celular achar o PC (recados cifrados). Dá para desligar na aba FORA DE CASA."
!define MUI_FINISHPAGE_RUN "$INSTDIR\${EXE}"
!define MUI_FINISHPAGE_RUN_TEXT "Abrir o Base Gamer agora"
!define MUI_FINISHPAGE_SHOWREADME ""
!define MUI_FINISHPAGE_SHOWREADME_TEXT "Baixar a saída de som virtual (opcional)"
!define MUI_FINISHPAGE_SHOWREADME_FUNCTION AbrirSiteSom
!define MUI_FINISHPAGE_SHOWREADME_NOTCHECKED
!define MUI_FINISHPAGE_TEXT "O Base Gamer foi instalado.$\r$\n$\r$\nSOM SÓ NO CELULAR (opcional): para o PC ficar mudo enquanto você joga, instale uma saída de som virtual gratuita, o VB-CABLE. Marque a opção abaixo para abrir o site oficial. No site, baixe o .zip, extraia, rode o VBCABLE_Setup_x64.exe como administrador e clique em Install Driver."

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "LICENCAS-instalador.txt"
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "PortugueseBR"

Function AbrirSiteSom
  ExecShell "open" "https://vb-audio.com/Cable/"
FunctionEnd

Function .onInit
!ifdef INNER
  WriteUninstaller "$EXEDIR\Desinstalar Base Gamer.exe"
  SetErrorLevel 0
  Quit
!endif
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "O Base Gamer precisa do Windows 10 ou 11 de 64 bits."
    Abort
  ${EndIf}
  SetRegView 64
FunctionEnd

Section "Base Gamer (programa do PC)" SecMain
  SectionIn RO
  SetShellVarContext current
  ; Fecha o Base Gamer se estiver aberto (senão o arquivo não pode ser trocado).
  nsExec::Exec 'taskkill /f /im ${EXE}'
  Sleep 800
  SetOutPath "$INSTDIR"
  File "${EXE}"
  File "LICENCAS.txt"
  File "basegamer.ico"
!ifdef PREBUILT_UNINST
  File "Desinstalar Base Gamer.exe"
!else
  WriteUninstaller "$INSTDIR\Desinstalar Base Gamer.exe"
!endif

  ; Menu Iniciar
  SetShellVarContext all
  CreateDirectory "$SMPROGRAMS\Base Gamer"
  CreateShortcut "$SMPROGRAMS\Base Gamer\Base Gamer.lnk" "$INSTDIR\${EXE}" "" "$INSTDIR\${EXE}" 0
  CreateShortcut "$SMPROGRAMS\Base Gamer\Desinstalar Base Gamer.lnk" "$INSTDIR\Desinstalar Base Gamer.exe"

  ; Firewall: libera só o programa do Base Gamer (porta UDP de jogo).
  nsExec::Exec 'netsh advfirewall firewall delete rule name="Base Gamer"'
  nsExec::Exec 'netsh advfirewall firewall add rule name="Base Gamer" dir=in action=allow program="$INSTDIR\${EXE}" enable=yes profile=any'

  ; "Aplicativos instalados" do Windows
  WriteRegStr HKLM "${UNINSTKEY}" "DisplayName" "Base Gamer"
  WriteRegStr HKLM "${UNINSTKEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "${UNINSTKEY}" "Publisher" "Base Gamer"
  WriteRegStr HKLM "${UNINSTKEY}" "DisplayIcon" "$INSTDIR\${EXE}"
  WriteRegStr HKLM "${UNINSTKEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKLM "${UNINSTKEY}" "UninstallString" '"$INSTDIR\Desinstalar Base Gamer.exe"'
  WriteRegDWORD HKLM "${UNINSTKEY}" "NoModify" 1
  WriteRegDWORD HKLM "${UNINSTKEY}" "NoRepair" 1
  WriteRegDWORD HKLM "${UNINSTKEY}" "EstimatedSize" 1500
SectionEnd

Section "Controle virtual de Xbox (ViGEmBus)" SecVigem
  ; Já instalado? Não instala de novo.
  ReadRegStr $0 HKLM "SYSTEM\CurrentControlSet\Services\ViGEmBus" "ImagePath"
  ${If} $0 != ""
    DetailPrint "Driver do controle (ViGEmBus) já está instalado."
  ${Else}
    DetailPrint "Instalando o driver do controle (ViGEmBus). Siga as telas do instalador dele."
    SetOutPath "$PLUGINSDIR"
    File "${VIGEM}"
    ExecWait '"$PLUGINSDIR\${VIGEM}"' $1
    DetailPrint "Instalador do ViGEmBus terminou (código $1)."
  ${EndIf}
SectionEnd

Section "Tela virtual (monitor desligado)" SecVdd
  ; Virtual Display Driver (MIT, assinado pela SignPath Foundation). O Base Gamer deixa essa tela
  ; desligada enquanto houver monitor conectado e liga ela quando todos os monitores somem.
  SetOutPath "$INSTDIR\telavirtual"
  File "telavirtual\MttVDD.inf"
  File "telavirtual\MttVDD.dll"
  File "telavirtual\MttVDD.cat"
  File "telavirtual\nefconw.exe"
  File "telavirtual\signpath.cer"
  ; Configuração da tela (1920x1080 e 1280x720, 60/120 Hz). Não troca a de quem já usava esse driver.
  ${IfNot} ${FileExists} "C:\VirtualDisplayDriver\vdd_settings.xml"
    CreateDirectory "C:\VirtualDisplayDriver"
    SetOutPath "C:\VirtualDisplayDriver"
    File "telavirtual\vdd_settings.xml"
    WriteRegDWORD HKLM "Software\BaseGamer" "TelaVirtualConfig" 1
  ${EndIf}
  ; Já existia (instalada por outro programa)? Então não é nossa para remover depois.
  ${DisableX64FSRedirection}
  nsExec::ExecToStack `powershell -NoProfile -ExecutionPolicy Bypass -Command "if (Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $$_.HardwareID -contains 'Root\MttVDD' }) { exit 1 } else { exit 0 }"`
  Pop $0
  Pop $1
  ${EnableX64FSRedirection}
  ${If} $0 == "0"
    WriteRegDWORD HKLM "Software\BaseGamer" "TelaVirtualInstalada" 1
  ${EndIf}
  DetailPrint "Instalando a tela virtual..."
  nsExec::Exec 'certutil -f -addstore TrustedPublisher "$INSTDIR\telavirtual\signpath.cer"'
  Pop $0
  nsExec::Exec '"$INSTDIR\telavirtual\nefconw.exe" --create-device-node --hardware-id Root\MttVDD --class-name Display --class-guid ${DISPLAYCLASS} --no-duplicates'
  Pop $0
  DetailPrint "Tela virtual: dispositivo (código $0)."
  nsExec::Exec '"$INSTDIR\telavirtual\nefconw.exe" --install-driver --inf-path "$INSTDIR\telavirtual\MttVDD.inf"'
  Pop $0
  DetailPrint "Tela virtual: driver (código $0)."
SectionEnd

Section "Atalho na área de trabalho" SecDesktop
  SetShellVarContext current
  CreateShortcut "$DESKTOP\Base Gamer.lnk" "$INSTDIR\${EXE}" "" "$INSTDIR\${EXE}" 0
SectionEnd

Section "Iniciar junto com o Windows" SecAutostart
  SetShellVarContext current
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Run" "BaseGamer" '"$INSTDIR\${EXE}" --tray'
SectionEnd

LangString DESC_Main ${LANG_PORTUGUESEBR} "O programa que transmite a tela, o som e recebe os comandos do celular."
LangString DESC_Vigem ${LANG_PORTUGUESEBR} "Faz os jogos verem um controle de Xbox. Sem ele, os comandos viram teclas do teclado (funciona em menos jogos)."
LangString DESC_Vdd ${LANG_PORTUGUESEBR} "Tela que só existe dentro do PC: entra sozinha quando o monitor é desligado, para você continuar jogando pelo celular."
LangString DESC_Desktop ${LANG_PORTUGUESEBR} "Cria um atalho do Base Gamer na área de trabalho."
LangString DESC_Autostart ${LANG_PORTUGUESEBR} "Abre escondido perto do relógio: o PC fica sempre pronto para jogar pelo celular, mesmo fora de casa."
!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecMain} $(DESC_Main)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecVigem} $(DESC_Vigem)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecVdd} $(DESC_Vdd)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecDesktop} $(DESC_Desktop)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecAutostart} $(DESC_Autostart)
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Function un.onInit
  SetRegView 64
FunctionEnd

Section "Uninstall"
  nsExec::Exec 'taskkill /f /im ${EXE}'
  Sleep 800
  nsExec::Exec 'netsh advfirewall firewall delete rule name="Base Gamer"'
  SetShellVarContext current
  DeleteRegValue HKCU "Software\Microsoft\Windows\CurrentVersion\Run" "BaseGamer"
  Delete "$DESKTOP\Base Gamer.lnk"
  SetShellVarContext all
  Delete "$SMPROGRAMS\Base Gamer\Base Gamer.lnk"
  Delete "$SMPROGRAMS\Base Gamer\Desinstalar Base Gamer.lnk"
  RMDir "$SMPROGRAMS\Base Gamer"
  Delete "$INSTDIR\${EXE}"
  Delete "$INSTDIR\LICENCAS.txt"
  Delete "$INSTDIR\basegamer.ico"
  ; Tela virtual: remove só se foi o Base Gamer que instalou.
  ReadRegDWORD $0 HKLM "Software\BaseGamer" "TelaVirtualInstalada"
  ${If} $0 == 1
    nsExec::Exec '"$INSTDIR\telavirtual\nefconw.exe" --remove-device-node --hardware-id Root\MttVDD --class-guid ${DISPLAYCLASS}'
  ${EndIf}
  ReadRegDWORD $0 HKLM "Software\BaseGamer" "TelaVirtualConfig"
  ${If} $0 == 1
    RMDir /r "C:\VirtualDisplayDriver"
  ${EndIf}
  DeleteRegKey HKLM "Software\BaseGamer"
  RMDir /r "$INSTDIR\telavirtual"
  Delete "$INSTDIR\Desinstalar Base Gamer.exe"
  RMDir "$INSTDIR"
  DeleteRegKey HKLM "${UNINSTKEY}"
  SetShellVarContext current
  MessageBox MB_YESNO|MB_ICONQUESTION "Apagar também as configurações do Base Gamer (celulares pareados, jogos adicionados e o log)?$\r$\n$\r$\nSe for reinstalar depois, escolha Não: assim os celulares continuam pareados." /SD IDNO IDNO keep
    RMDir /r "$APPDATA\BaseGamer"
  keep:
  ; O driver do controle (ViGEmBus) fica: outros programas (ex.: DS4Windows) também usam.
  ; Para remover, use "Aplicativos instalados" do Windows.
SectionEnd
