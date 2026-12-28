
#define STANDALONE
#include <apitest.h>

extern void func_BcdStoreAccess(void);
extern void func_BuiltinServiceSecurity(void);
extern void func_AclCanonical(void);
extern void func_AuditPolicy(void);
extern void func_ObjectAudit(void);
extern void func_ObjectAuditBoot(void);
extern void func_EventLogSecurity(void);
extern void func_EventSourceLate(void);
extern void func_AddMandatoryAce(void);
extern void func_ControlServiceEx(void);
extern void func_ConvertToAutoInherit(void);
extern void func_ServiceSidInfo(void);
extern void func_SubscribeServiceChange(void);
extern void func_NotifyServiceManager(void);
extern void func_CopySid(void);
extern void func_RedistributableFileOwner(void);
extern void func_CreateProcessWithLogon(void);
extern void func_CreateProcessWithToken(void);
extern void func_CreateProcessWithTokenChild(void);
extern void func_CreateService(void);
extern void func_CredManager(void);
extern void func_CryptCreateHash(void);
extern void func_DuplicateTokenEx(void);
extern void func_EnableTraceEx(void);
extern void func_EventTrace(void);
extern void func_EnumerateTraceGuidsEx(void);
extern void func_GetFileSecurity(void);
extern void func_eventlog_supp(void);
extern void func_Hash(void);
extern void func_HKEY_CLASSES_ROOT(void);
extern void func_InitiateShutdown(void);
extern void func_ImpersonateRestricted(void);
extern void func_IntegrityLabels(void);
extern void func_LogonProcess(void);
extern void func_LogonSpecialAccount(void);
extern void func_LogonSession(void);
extern void func_LogonSessionEnd(void);
extern void func_LogonUserNetwork(void);
extern void func_LogonUserRestriction(void);
extern void func_IsTextUnicode(void);
extern void func_BackupIntent(void);
extern void func_DaclProtection(void);
extern void func_LabelInheritance(void);
extern void func_SaclPropagation(void);
extern void func_SetEntriesGrant(void);
extern void func_LocalSystemPrivileges(void);
extern void func_LockServiceDatabase(void);
extern void func_TokenDefaultDacl(void);
extern void func_LookupAccountName(void);
extern void func_LookupAccountSid(void);
extern void func_MachineGuid(void);
extern void func_NotifyBootConfigStatus(void);
extern void func_NullSacl(void);
extern void func_WindowsVersionValues(void);
extern void func_OpenTrace(void);
extern void func_PrivilegeNames(void);
extern void func_QueryServiceConfig(void);
extern void func_QueryServiceConfig2(void);
extern void func_RegCreateKeyEx(void);
extern void func_RegCreateKeyTransacted(void);
extern void func_RegEnumKey(void);
extern void func_RegEnumValueW(void);
extern void func_RegFlushKey(void);
extern void func_RegCreateKeyLink(void);
extern void func_RegNotifyThreadAgnostic(void);
extern void func_RegNotifyThreadExit(void);
extern void func_RegLoadAppKey(void);
extern void func_RegLoadMUIString(void);
extern void func_RegOpenKeyExW(void);
extern void func_RegOpenKeyTransacted(void);
extern void func_RegQueryInfoKey(void);
extern void func_RegQueryMultipleValues(void);
extern void func_RegQueryValueExW(void);
extern void func_RtlEncryptMemory(void);
extern void func_SaferIdentifyLevel(void);
extern void func_SaferLevels(void);
extern void func_SaferRules(void);
extern void func_SddlMandatoryLabel(void);
extern void func_SddlNullAcl(void);
extern void func_SechostTraceForward(void);
extern void func_SeclogonCaller(void);
extern void func_ServiceArgs(void);
extern void func_ServiceStartReason(void);
extern void func_ServiceConfig2(void);
extern void func_ServiceCrash(void);
extern void func_ServiceEnv(void);
extern void func_ServiceRegistryState(void);
extern void func_TriggerInfo(void);
extern void func_ServiceLongArgs(void);
extern void func_ServiceNetwork(void);
extern void func_ServicePowerSetting(void);
extern void func_StartServiceCtrlDispatcher(void);
extern void func_TokenBnoIsolation(void);
extern void func_TokenLinkedToken(void);
extern void func_TokenLua(void);
extern void func_TokenMembership(void);
extern void func_RegUserClasses(void);
extern void func_RegVirtualization(void);
extern void func_TraceControlCodes(void);
extern void func_TraceEvents(void);
extern void func_TokenDefaultPrivileges(void);
extern void func_TokenIntegrity(void);
extern void func_TokenIntegrityLevel(void);
extern void func_TokenSplitLogon(void);
extern void func_TokenUac(void);
extern void func_UacPolicy(void);
extern void func_TraceGuids(void);
extern void func_UserHiveAccess(void);

const struct test winetest_testlist[] =
{
    { "BcdStoreAccess", func_BcdStoreAccess },
    { "BuiltinServiceSecurity", func_BuiltinServiceSecurity },
    { "AclCanonical", func_AclCanonical },
    { "AuditPolicy", func_AuditPolicy },
    { "ObjectAudit", func_ObjectAudit },
    { "ObjectAuditBoot", func_ObjectAuditBoot },
    { "EventLogSecurity", func_EventLogSecurity },
    { "EventSourceLate", func_EventSourceLate },
    { "AddMandatoryAce", func_AddMandatoryAce },
    { "ControlServiceEx", func_ControlServiceEx },
    { "ConvertToAutoInherit", func_ConvertToAutoInherit },
    { "ServiceSidInfo", func_ServiceSidInfo },
    { "SubscribeServiceChange", func_SubscribeServiceChange },
    { "NotifyServiceManager", func_NotifyServiceManager },
    { "CopySid", func_CopySid },
    { "RedistributableFileOwner", func_RedistributableFileOwner },
    { "CreateProcessWithLogon", func_CreateProcessWithLogon },
    { "CreateProcessWithToken", func_CreateProcessWithToken },
    { "CreateProcessWithTokenChild", func_CreateProcessWithTokenChild },
    { "CreateService", func_CreateService },
    { "CredManager", func_CredManager },
    { "CryptCreateHash", func_CryptCreateHash },
    { "DuplicateTokenEx", func_DuplicateTokenEx },
    { "EnableTraceEx", func_EnableTraceEx },
    { "EventTrace", func_EventTrace },
    { "EnumerateTraceGuidsEx", func_EnumerateTraceGuidsEx },
    { "eventlog_supp", func_eventlog_supp },
    { "GetFileSecurity", func_GetFileSecurity },
    { "Hash", func_Hash },
    { "HKEY_CLASSES_ROOT", func_HKEY_CLASSES_ROOT },
    { "InitiateShutdown", func_InitiateShutdown },
    { "ImpersonateRestricted", func_ImpersonateRestricted },
    { "IntegrityLabels", func_IntegrityLabels },
    { "LogonProcess", func_LogonProcess },
    { "LogonSpecialAccount", func_LogonSpecialAccount },
    { "LogonSession", func_LogonSession },
    { "LogonSessionEnd", func_LogonSessionEnd },
    { "LogonUserNetwork", func_LogonUserNetwork },
    { "LogonUserRestriction", func_LogonUserRestriction },
    { "IsTextUnicode" , func_IsTextUnicode },
    { "TokenDefaultDacl", func_TokenDefaultDacl },
    { "BackupIntent", func_BackupIntent },
    { "DaclProtection", func_DaclProtection },
    { "LabelInheritance", func_LabelInheritance },
    { "SaclPropagation", func_SaclPropagation },
    { "SetEntriesGrant", func_SetEntriesGrant },
    { "LocalSystemPrivileges", func_LocalSystemPrivileges },
    { "LockServiceDatabase" , func_LockServiceDatabase },
    { "LookupAccountName", func_LookupAccountName },
    { "LookupAccountSid", func_LookupAccountSid },
    { "MachineGuid", func_MachineGuid },
    { "NotifyBootConfigStatus", func_NotifyBootConfigStatus },
    { "NullSacl", func_NullSacl },
    { "WindowsVersionValues", func_WindowsVersionValues },
    { "OpenTrace", func_OpenTrace },
    { "PrivilegeNames", func_PrivilegeNames },
    { "QueryServiceConfig", func_QueryServiceConfig },
    { "QueryServiceConfig2", func_QueryServiceConfig2 },
    { "RegCreateKeyEx", func_RegCreateKeyEx },
    { "RegCreateKeyTransacted", func_RegCreateKeyTransacted },
    { "RegEnumKey", func_RegEnumKey },
    { "RegEnumValueW", func_RegEnumValueW },
    { "RegFlushKey", func_RegFlushKey },
    { "RegCreateKeyLink", func_RegCreateKeyLink },
    { "RegNotifyThreadAgnostic", func_RegNotifyThreadAgnostic },
    { "RegNotifyThreadExit", func_RegNotifyThreadExit },
    { "RegLoadAppKey", func_RegLoadAppKey },
    { "RegLoadMUIString", func_RegLoadMUIString },
    { "RegQueryInfoKey", func_RegQueryInfoKey },
    { "RegQueryMultipleValues", func_RegQueryMultipleValues },
    { "RegOpenKeyExW", func_RegOpenKeyExW },
    { "RegOpenKeyTransacted", func_RegOpenKeyTransacted },
    { "RegQueryValueExW", func_RegQueryValueExW },
    { "RtlEncryptMemory", func_RtlEncryptMemory },
    { "SaferIdentifyLevel", func_SaferIdentifyLevel },
    { "SaferLevels", func_SaferLevels },
    { "SaferRules", func_SaferRules },
    { "SddlMandatoryLabel", func_SddlMandatoryLabel },
    { "SddlNullAcl", func_SddlNullAcl },
    { "SechostTraceForward", func_SechostTraceForward },
    { "SeclogonCaller", func_SeclogonCaller },
    { "ServiceArgs", func_ServiceArgs },
    { "ServiceStartReason", func_ServiceStartReason },
    { "ServiceConfig2", func_ServiceConfig2 },
    { "ServiceCrash", func_ServiceCrash },
    { "ServiceEnv", func_ServiceEnv },
    { "ServiceRegistryState", func_ServiceRegistryState },
    { "TriggerInfo", func_TriggerInfo },
    { "ServiceLongArgs", func_ServiceLongArgs },
    { "ServiceNetwork", func_ServiceNetwork },
    { "ServicePowerSetting", func_ServicePowerSetting },
    { "StartServiceCtrlDispatcher", func_StartServiceCtrlDispatcher },
    { "TokenBnoIsolation", func_TokenBnoIsolation },
    { "TokenLinkedToken", func_TokenLinkedToken },
    { "TokenLua", func_TokenLua },
    { "TokenMembership", func_TokenMembership },
    { "RegUserClasses", func_RegUserClasses },
    { "RegVirtualization", func_RegVirtualization },
    { "TraceControlCodes", func_TraceControlCodes },
    { "TraceEvents", func_TraceEvents },
    { "TokenDefaultPrivileges", func_TokenDefaultPrivileges },
    { "TokenIntegrity", func_TokenIntegrity },
    { "TokenIntegrityLevel", func_TokenIntegrityLevel },
    { "TokenSplitLogon", func_TokenSplitLogon },
    { "TokenUac", func_TokenUac },
    { "UacPolicy", func_UacPolicy },
    { "TraceGuids", func_TraceGuids },
    { "UserHiveAccess", func_UserHiveAccess },
    { 0, 0 }
};
