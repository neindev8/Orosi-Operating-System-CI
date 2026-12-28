
include_directories(${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl ${CMAKE_CURRENT_BINARY_DIR})
add_rpc_files(client ${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl/seclogon.idl)

list(APPEND SOURCE
    BcdStoreAccess.c
    BuiltinServiceSecurity.c
    AclCanonical.c
    AuditPolicy.c
    ObjectAudit.c
    EventLogSecurity.c
    EventSourceLate.c
    AddMandatoryAce.c
    ControlServiceEx.c
    ConvertToAutoInherit.c
    ServiceSidInfo.c
    ServiceStartReason.c
    SubscribeServiceChange.c
    NullDacl.c
    NotifyServiceManager.c
    CopySid.c
    RedistributableFileOwner.c
    CreateProcessWithLogon.c
    CreateProcessWithToken.c
    CreateProcessWithTokenChild.c
    CreateService.c
    CredManager.c
    CryptCreateHash.c
    DuplicateTokenEx.c
    EnableTraceEx.c
    EventTrace.c
    EnumerateTraceGuidsEx.c
    eventlog.c
    GetFileSecurity.c
    Hash.c
    HKEY_CLASSES_ROOT.c
    InitiateShutdown.c
    IntegrityLabels.c
    LogonProcess.c
    LogonSpecialAccount.c
    LogonSession.c
    LogonSessionEnd.c
    LogonUserNetwork.c
    LogonUserRestriction.c
    IsTextUnicode.c
    BackupIntent.c
    DaclProtection.c
    LabelInheritance.c
    SaclPropagation.c
    SetEntriesGrant.c
    LocalSystemPrivileges.c
    LockServiceDatabase.c
    LookupAccountName.c
    LookupAccountSid.c
    MachineGuid.c
    NotifyBootConfigStatus.c
    NullSacl.c
    WindowsVersionValues.c
    OpenTrace.c
    PrivilegeNames.c
    QueryServiceConfig.c
    QueryServiceConfig2.c
    RegCreateKeyEx.c
    RegCreateKeyTransacted.c
    RegEnumKey.c
    RegEnumValueW.c
    RegFlushKey.c
    RegCreateKeyLink.c
    RegNotifyThreadAgnostic.c
    RegNotifyThreadExit.c
    RegLoadAppKey.c
    RegLoadMUIString.c
    RegOpenKeyExW.c
    RegOpenKeyTransacted.c
    RegQueryInfoKey.c
    RegQueryMultipleValues.c
    RegQueryValueExW.c
    RegUserClasses.c
    RegVirtualization.c
    RtlEncryptMemory.c
    SaferIdentifyLevel.c
    SaferLevels.c
    SaferRules.c
    SddlMandatoryLabel.c
    SddlNullAcl.c
    SechostTraceForward.c
    SeclogonCaller.c
    ServiceArgs.c
    ServiceConfig2.c
    ServiceCrash.c
    ServiceEnv.c
    ServiceRegistryState.c
    ServiceLongArgs.c
    ServiceNetwork.c
    ServicePowerSetting.c
    StartServiceCtrlDispatcher.c
    TriggerInfo.c
    TokenBnoIsolation.c
    TokenLinkedToken.c
    TokenLua.c
    TokenMembership.c
    TraceControlCodes.c
    TraceEvents.c
    TokenDefaultPrivileges.c
    TokenIntegrity.c
    TokenIntegrityLevel.c
    TokenSplitLogon.c
    TokenUac.c
    UacPolicy.c
    TraceGuids.c
    UserHiveAccess.c
    svchlp.c)

list(APPEND PCH_SKIP_SOURCE
    testlist.c
    ${CMAKE_CURRENT_BINARY_DIR}/seclogon_c.c)

add_executable(advapi32_apitest
    ${SOURCE}
    ${PCH_SKIP_SOURCE})

target_link_libraries(advapi32_apitest wine ${PSEH_LIB})
set_module_type(advapi32_apitest win32cui)
add_importlibs(advapi32_apitest advapi32 iphlpapi ws2_32 user32 netapi32 userenv rpcrt4 msvcrt kernel32 ntdll)
add_pch(advapi32_apitest precomp.h "${PCH_SKIP_SOURCE}")
add_rostests_file(TARGET advapi32_apitest)
