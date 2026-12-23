// Orosi: VM readback tests of the Services, Device Manager and System Configuration modules (MR-ACCEPTANCE).
// Each test runs the console's own code (providers, operations.cpp, msconfig_dialog.cpp) and reads the
// system state back through an independent path (SCM, CfgMgr32, wevtapi, a second boot store handle).
// Language: C++.
#include "console.hpp"
#include "devmgr.hpp"
#include "fsmgmt.hpp"
#include "msconfig_pages.hpp"
#include <array>
#include <map>
#include <set>
#include <winevt.h>
#include <evntprov.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <bcdstore.h>
#include <sddl.h>
#include <aclapi.h>
#include <lm.h>
#include <wincrypt.h>
#include <wbemidl.h>
#include <cstdio>
#include <algorithm>
#include <commctrl.h>
#include <aclui.h>
using namespace orosi;
namespace {
int passed=0,failed=0;
void check(bool ok,const Text& what){wprintf(L"%ls %d - %ls\n",ok?L"ok":L"not ok",passed+failed+1,what.c_str());(ok?passed:failed)++;fflush(stdout);}
template<class F> void step(const Text& what,F f){try{f();}catch(const Failure& e){check(false,what+L": "+describe(e));}catch(...){check(false,what+L": exception");}}
struct Sc{SC_HANDLE h;~Sc(){if(h)CloseServiceHandle(h);}};
// Independent SCM reads (not operations.cpp).
struct Raw{DWORD state=0,accepted=0,start=0,type=0;bool delayed=false,nonCrash=false;Text account,group,command,rebootMessage;DWORD reset=0,actions=0;SC_ACTION first{},second{};};
Raw raw(const Text& name){
    Raw r;Sc m{OpenSCManagerW(nullptr,nullptr,SC_MANAGER_CONNECT)};Sc s{m.h?OpenServiceW(m.h,name.c_str(),SERVICE_QUERY_CONFIG|SERVICE_QUERY_STATUS):nullptr};
    if(!s.h)throw Failure{L"Open "+name+L" for readback",GetLastError(),false};
    SERVICE_STATUS_PROCESS st{};DWORD n=0;QueryServiceStatusEx(s.h,SC_STATUS_PROCESS_INFO,reinterpret_cast<BYTE*>(&st),sizeof(st),&n);r.state=st.dwCurrentState;r.accepted=st.dwControlsAccepted;
    QueryServiceConfigW(s.h,nullptr,0,&n);std::vector<BYTE> b(n?n:1);if(n&&QueryServiceConfigW(s.h,reinterpret_cast<QUERY_SERVICE_CONFIGW*>(b.data()),n,&n)){
        auto q=reinterpret_cast<QUERY_SERVICE_CONFIGW*>(b.data());r.start=q->dwStartType;r.type=q->dwServiceType;r.account=q->lpServiceStartName?q->lpServiceStartName:L"";r.group=q->lpLoadOrderGroup?q->lpLoadOrderGroup:L"";}
    SERVICE_DELAYED_AUTO_START_INFO d{};if(QueryServiceConfig2W(s.h,SERVICE_CONFIG_DELAYED_AUTO_START_INFO,reinterpret_cast<BYTE*>(&d),sizeof(d),&n))r.delayed=d.fDelayedAutostart!=FALSE;
    n=0;QueryServiceConfig2W(s.h,SERVICE_CONFIG_FAILURE_ACTIONS,nullptr,0,&n);
    if(n){std::vector<BYTE> f(n);if(QueryServiceConfig2W(s.h,SERVICE_CONFIG_FAILURE_ACTIONS,f.data(),n,&n)){auto a=reinterpret_cast<SERVICE_FAILURE_ACTIONSW*>(f.data());
        r.reset=a->dwResetPeriod;r.actions=a->cActions;r.command=a->lpCommand?a->lpCommand:L"";r.rebootMessage=a->lpRebootMsg?a->lpRebootMsg:L"";
        if(a->cActions)r.first=a->lpsaActions[0];if(a->cActions>1)r.second=a->lpsaActions[1];}}
    SERVICE_FAILURE_ACTIONS_FLAG fl{};if(QueryServiceConfig2W(s.h,SERVICE_CONFIG_FAILURE_ACTIONS_FLAG,reinterpret_cast<BYTE*>(&fl),sizeof(fl),&n))r.nonCrash=fl.fFailureActionsOnNonCrashFailures!=FALSE;
    return r;
}
Text stateText(DWORD s){switch(s){case SERVICE_RUNNING:return L"Running";case SERVICE_STOPPED:return L"";case SERVICE_PAUSED:return L"Paused";
    case SERVICE_START_PENDING:return L"Starting";case SERVICE_STOP_PENDING:return L"Stopping";case SERVICE_PAUSE_PENDING:return L"Pausing";case SERVICE_CONTINUE_PENDING:return L"Resuming";default:return std::to_wstring(s);}}
Text accountText(Text a){if(!_wcsicmp(a.c_str(),L"LocalSystem"))return L"Local System";if(!_wcsnicmp(a.c_str(),L"NT AUTHORITY\\",13))return a.substr(13);return a;}
bool startMatches(const Text& cell,DWORD start,bool delayed){
    Text base=start==SERVICE_AUTO_START?L"Automatic":start==SERVICE_DEMAND_START?L"Manual":start==SERVICE_DISABLED?L"Disabled":start==SERVICE_BOOT_START?L"Boot":L"System";
    if(cell.compare(0,base.size(),base))return false;return start!=SERVICE_AUTO_START||(cell.find(L"Delayed")!=Text::npos)==delayed;}

// cells: the Services, Event Viewer and Device Manager rows equal an independent read of the same state.
void cells(){
    Target t;Rows rows;step(L"Services provider reads",[&]{rows=inspect(Module::Services,t,[]{return false;});check(!rows.empty(),L"Services rows: "+std::to_wstring(rows.size()));});
    size_t bad=0,n=0;Text first;
    for(auto& r:rows){if(r.cells.size()<5){++bad;continue;}++n;try{auto x=raw(r.name);
            bool ok=startMatches(r.cells[3],x.start,x.delayed)&&r.cells[4]==accountText(x.account)&&(r.cells[2]==stateText(x.state)||x.state==SERVICE_START_PENDING||x.state==SERVICE_STOP_PENDING);
            if(!ok){++bad;if(first.empty())first=r.name+L" ["+r.cells[2]+L"|"+r.cells[3]+L"|"+r.cells[4]+L"] vs ["+stateText(x.state)+L"|"+std::to_wstring(x.start)+L"|"+accountText(x.account)+L"]";}}
        catch(const Failure&){++bad;}}
    check(n&&!bad,L"Services Status/Startup Type/Log On As cells == SCM for "+std::to_wstring(n)+L" services"+(first.empty()?L"":L"; first mismatch "+first));
    t.channel=L"System";step(L"Event Viewer rows",[&]{auto ev=inspect(Module::Events,t,[]{return false;});size_t cmp=0,mism=0;
        for(size_t i=0;i<ev.size()&&i<10;++i){auto& r=ev[i];if(r.cells.size()<5||r.identity.size()!=8){++mism;continue;}ULONGLONG id;memcpy(&id,r.identity.data(),8);
            auto q=EvtQuery(nullptr,L"System",(L"*[System[EventRecordID="+std::to_wstring(id)+L"]]").c_str(),EvtQueryChannelPath);EVT_HANDLE e=nullptr;DWORD c=0;
            if(!q||!EvtNext(q,1,&e,3000,0,&c)){if(q)EvtClose(q);++mism;continue;}
            auto ctx=EvtCreateRenderContext(0,nullptr,EvtRenderContextSystem);DWORD bytes=0,props=0;EvtRender(ctx,e,EvtRenderEventValues,0,nullptr,&bytes,&props);std::vector<BYTE> b(bytes?bytes:1);
            if(EvtRender(ctx,e,EvtRenderEventValues,bytes,b.data(),&bytes,&props)){auto v=reinterpret_cast<EVT_VARIANT*>(b.data());++cmp;
                if(r.cells[3]!=std::to_wstring(v[EvtSystemEventID].UInt16Val)||r.cells[2]!=(v[EvtSystemProviderName].StringVal?v[EvtSystemProviderName].StringVal:L""))++mism;}
            EvtClose(ctx);EvtClose(e);EvtClose(q);}
        check(cmp&&!mism,L"Event Viewer Event ID/Source cells == EvtRender of the same record ("+std::to_wstring(cmp)+L" compared, "+std::to_wstring(mism)+L" mismatched)");});
    step(L"Device Manager rows",[&]{auto dv=inspect(Module::Devices,t,[]{return false;});HDEVINFO h=SetupDiGetClassDevsW(nullptr,nullptr,nullptr,DIGCF_ALLCLASSES|DIGCF_PRESENT);DWORD count=0;
        SP_DEVINFO_DATA d{sizeof(d)};while(SetupDiEnumDeviceInfo(h,count,&d))++count;SetupDiDestroyDeviceInfoList(h);
        check(dv.size()==count,L"Device Manager rows ("+std::to_wstring(dv.size())+L") == SetupDiGetClassDevs present ("+std::to_wstring(count)+L")");});
}
// services <name>: start, stop, pause/resume, startup type incl. delayed, logon account, recovery; restores everything.
void services(const Text& name){
    Target t;Raw orig;step(L"read "+name,[&]{orig=raw(name);});ServiceConfig cfg;step(L"console config read",[&]{cfg=readServiceConfig(t,name);});
    step(L"stop",[&]{if(raw(name).state!=SERVICE_STOPPED){controlService(t,name,ServiceOp::Stop);waitServiceState(t,name,SERVICE_STOPPED,30000);}check(raw(name).state==SERVICE_STOPPED,L"stop "+name+L" -> SCM STOPPED");});
    step(L"start",[&]{controlService(t,name,ServiceOp::Start);waitServiceState(t,name,SERVICE_RUNNING,30000);check(raw(name).state==SERVICE_RUNNING,L"start "+name+L" -> SCM RUNNING");});
    step(L"start parameters",[&]{controlService(t,name,ServiceOp::Stop);waitServiceState(t,name,SERVICE_STOPPED,30000);
        startServiceWithParameters(t,name,L"-orosi \"two words\"");waitServiceState(t,name,SERVICE_RUNNING,30000);check(raw(name).state==SERVICE_RUNNING,L"start with parameters -> SCM RUNNING");});
    step(L"pause/resume",[&]{auto x=raw(name);
        if(x.accepted&SERVICE_ACCEPT_PAUSE_CONTINUE){controlService(t,name,ServiceOp::Pause);waitServiceState(t,name,SERVICE_PAUSED,30000);check(raw(name).state==SERVICE_PAUSED,L"pause -> SCM PAUSED");
            controlService(t,name,ServiceOp::Resume);waitServiceState(t,name,SERVICE_RUNNING,30000);check(raw(name).state==SERVICE_RUNNING,L"resume -> SCM RUNNING");}
        else{DWORD code=0;try{controlService(t,name,ServiceOp::Pause);}catch(const Failure& f){code=f.code;}
            check(code==ERROR_INVALID_SERVICE_CONTROL&&raw(name).state==SERVICE_RUNNING,L"pause refused (service does not accept pause): error "+std::to_wstring(code)+L", still RUNNING");}});
    step(L"startup manual",[&]{setServiceStartup(t,name,SERVICE_DEMAND_START,false);auto x=raw(name);check(x.start==SERVICE_DEMAND_START,L"startup Manual -> SCM DEMAND_START");});
    step(L"startup delayed",[&]{if(orig.group.empty()){setServiceStartup(t,name,SERVICE_AUTO_START,true);auto x=raw(name);check(x.start==SERVICE_AUTO_START&&x.delayed,L"startup Automatic (Delayed Start) -> SCM AUTO_START + delayed");}
        else{DWORD code=0;try{setServiceStartup(t,name,SERVICE_AUTO_START,true);}catch(const Failure& f){code=f.code;}
            check(code==ERROR_INVALID_PARAMETER&&!raw(name).delayed,L"delayed start refused for load-order group "+orig.group+L" (Windows contract): error "+std::to_wstring(code)+L", not delayed");}});
    step(L"startup restore",[&]{setServiceStartup(t,name,orig.start,orig.delayed);auto x=raw(name);check(x.start==orig.start&&x.delayed==orig.delayed,L"startup restored");});
    step(L"logon account",[&]{setServiceAccount(t,name,L"NT AUTHORITY\\LocalService",L"");check(!_wcsicmp(raw(name).account.c_str(),L"NT AUTHORITY\\LocalService"),L"Log On As LocalService -> SCM lpServiceStartName");
        setServiceAccount(t,name,orig.account,L"");check(!_wcsicmp(raw(name).account.c_str(),orig.account.c_str()),L"Log On As restored ("+orig.account+L")");});
    step(L"recovery",[&]{ServiceRecovery r;r.actions[0]=SC_ACTION_RESTART;r.actions[1]=SC_ACTION_RESTART;r.delayMs[0]=r.delayMs[1]=60000;r.resetSeconds=86400;setServiceRecovery(t,name,r);
        auto x=raw(name);check(x.reset==86400&&x.actions==3&&x.first.Type==SC_ACTION_RESTART&&x.first.Delay==60000,L"recovery restart/restart/none, reset 1 day -> SCM failure actions");
        setServiceRecovery(t,name,cfg.recovery);auto y=raw(name);check(y.reset==orig.reset&&y.actions==orig.actions&&y.command==orig.command&&(!orig.actions||(y.first.Type==orig.first.Type&&y.first.Delay==orig.first.Delay)),
            L"recovery restored: "+std::to_wstring(y.actions)+L" actions, reset "+std::to_wstring(y.reset)+L" (was "+std::to_wstring(orig.actions)+L", "+std::to_wstring(orig.reset)+L")");});
    step(L"recovery program, reboot and stops with errors",[&]{Text program,parameters;bool fail=false;
        Text cmd=joinRecoveryCommand(L"C:\\Program Files\\Orosi\\notify.exe",L"-service x",true);splitRecoveryCommand(cmd,program,parameters,fail);
        check(cmd==L"\"C:\\Program Files\\Orosi\\notify.exe\" -service x /fail=%1%"&&program==L"C:\\Program Files\\Orosi\\notify.exe"&&parameters==L"-service x"&&fail,L"Run program command: "+cmd);
        ServiceRecovery r;r.actions[0]=SC_ACTION_RUN_COMMAND;r.actions[1]=SC_ACTION_REBOOT;r.delayMs[0]=60000;r.delayMs[1]=120000;r.resetSeconds=172800;r.command=cmd;
        r.rebootMessage=L"Orosi recovery test";r.onNonCrashFailures=true;setServiceRecovery(t,name,r);auto x=raw(name);
        check(x.first.Type==SC_ACTION_RUN_COMMAND&&x.second.Type==SC_ACTION_REBOOT&&x.second.Delay==120000&&x.command==cmd&&x.rebootMessage==r.rebootMessage&&x.nonCrash,
            L"recovery run program + restart computer (2 min, message) + stops with errors -> SCM failure actions and flag");
        auto c=readServiceConfig(t,name);check(c.recovery.rebootMessage==r.rebootMessage&&c.recovery.onNonCrashFailures&&c.recovery.command==cmd,L"console reads the same recovery");
        setServiceRecovery(t,name,cfg.recovery);auto y=raw(name);check(y.command==orig.command&&y.rebootMessage==orig.rebootMessage&&y.nonCrash==orig.nonCrash&&y.actions==orig.actions,L"recovery restored (command, message, flag)");});
    step(L"interact with desktop",[&]{if(!_wcsicmp(orig.account.c_str(),L"LocalSystem")&&(orig.type&(SERVICE_WIN32_OWN_PROCESS|SERVICE_WIN32_SHARE_PROCESS))){
            setServiceAccount(t,name,L"LocalSystem",L"",1);check((raw(name).type&SERVICE_INTERACTIVE_PROCESS)!=0&&readServiceConfig(t,name).interactive,L"Allow service to interact with desktop -> SERVICE_INTERACTIVE_PROCESS");
            setServiceAccount(t,name,L"LocalSystem",L"",(orig.type&SERVICE_INTERACTIVE_PROCESS)?1:0);check(raw(name).type==orig.type,L"service type restored");}
        else check(true,L"interact with desktop: "+name+L" does not run as LocalSystem, skipped");});
    step(L"state restore",[&]{if(orig.state==SERVICE_STOPPED){controlService(t,name,ServiceOp::Stop);waitServiceState(t,name,SERVICE_STOPPED,30000);}else waitServiceState(t,name,orig.state,30000);
        check(raw(name).state==orig.state,L"run state restored ("+std::to_wstring(orig.state)+L")");});
}
// delayed: Automatic (Delayed Start) on a service outside any load-order group, read back, restored.
void delayed(){Text name;Sc m{OpenSCManagerW(nullptr,nullptr,SC_MANAGER_CONNECT|SC_MANAGER_ENUMERATE_SERVICE)};std::vector<BYTE> buf(256*1024);DWORD need=0,count=0,resume=0;
    if(m.h&&EnumServicesStatusExW(m.h,SC_ENUM_PROCESS_INFO,SERVICE_WIN32,SERVICE_STATE_ALL,buf.data(),DWORD(buf.size()),&need,&count,&resume,nullptr)){auto e=reinterpret_cast<ENUM_SERVICE_STATUS_PROCESSW*>(buf.data());
        for(DWORD i=0;i<count&&name.empty();++i){try{auto x=raw(e[i].lpServiceName);if(x.group.empty()&&x.start==SERVICE_DEMAND_START)name=e[i].lpServiceName;}catch(const Failure&){}}}
    check(!name.empty(),L"service without load-order group: "+name);if(name.empty())return;Target t;Raw orig=raw(name);
    step(L"delayed set",[&]{setServiceStartup(t,name,SERVICE_AUTO_START,true);auto x=raw(name);check(x.start==SERVICE_AUTO_START&&x.delayed,L"startup Automatic (Delayed Start) -> SCM AUTO_START + delayed");
        auto c=readServiceConfig(t,name);check(startupLabel(c).find(L"Delayed Start")!=Text::npos,L"Startup Type column shows "+startupLabel(c));});
    step(L"delayed restore",[&]{setServiceStartup(t,name,orig.start,orig.delayed);auto x=raw(name);check(x.start==orig.start&&x.delayed==orig.delayed,L"startup restored");});
}
// device <instance|auto>: disable, enable, uninstall, scan for hardware changes; CfgMgr32 readback.
Text pickDevice(){HDEVINFO h=SetupDiGetClassDevsW(nullptr,L"ACPI",nullptr,DIGCF_ALLCLASSES|DIGCF_PRESENT);Text found;SP_DEVINFO_DATA d{sizeof(d)};
    for(DWORD i=0;found.empty()&&SetupDiEnumDeviceInfo(h,i,&d);++i){wchar_t cls[64]{},id[MAX_DEVICE_ID_LEN]{};DWORD type=0;
        if(SetupDiGetDeviceRegistryPropertyW(h,&d,SPDRP_CLASS,&type,reinterpret_cast<BYTE*>(cls),sizeof(cls)-2,nullptr)&&!_wcsicmp(cls,L"Ports")&&SetupDiGetDeviceInstanceIdW(h,&d,id,MAX_DEVICE_ID_LEN,nullptr))found=id;}
    SetupDiDestroyDeviceInfoList(h);return found;}
void device(Text instance){
    if(instance==L"auto")instance=pickDevice();check(!instance.empty(),L"test device: "+instance);if(instance.empty())return;
    auto cm=[&](ULONG& status,ULONG& problem){DEVINST d=0;if(CM_Locate_DevNodeW(&d,const_cast<DEVINSTID_W>(instance.c_str()),CM_LOCATE_DEVNODE_NORMAL)!=CR_SUCCESS)return false;
        return CM_Get_DevNode_Status(&status,&problem,d,0)==CR_SUCCESS;};
    step(L"disable",[&]{bool restart=setDeviceEnabled(instance,false);ULONG s=0,p=0;bool ok=cm(s,p);
        check(ok&&(s&DN_HAS_PROBLEM)&&p==CM_PROB_DISABLED,L"disable -> CM_Get_DevNode_Status problem CM_PROB_DISABLED (problem "+std::to_wstring(p)+(restart?L", restart required":L"")+L")");});
    step(L"enable",[&]{setDeviceEnabled(instance,true);ULONG s=0,p=0;bool ok=cm(s,p);check(ok&&!((s&DN_HAS_PROBLEM)&&p==CM_PROB_DISABLED),L"enable -> no CM_PROB_DISABLED (status 0x"+std::to_wstring(s)+L")");});
    step(L"uninstall",[&]{uninstallDevice(instance);DEVINST d=0;auto cr=CM_Locate_DevNodeW(&d,const_cast<DEVINSTID_W>(instance.c_str()),CM_LOCATE_DEVNODE_NORMAL);
        check(cr!=CR_SUCCESS,L"uninstall -> CM_Locate_DevNode no longer finds a present devnode (cr "+std::to_wstring(cr)+L")");});
    step(L"scan",[&]{rescanDevices();ULONG s=0,p=0;bool ok=false;for(int i=0;i<20&&!ok;++i){ok=cm(s,p);if(!ok)Sleep(500);}
        check(ok,L"scan for hardware changes -> devnode present again (status 0x"+std::to_wstring(s)+L", problem "+std::to_wstring(p)+L")");});
}
// boot: msconfig Boot tab code writes timeout/safeboot/quietboot; a second store handle reads them; restore.
struct Direct{PBCD_STORE s=nullptr;GUID bootmgr{};Direct(){if(BcdOpenSystemStore(&s)==ERROR_SUCCESS)BcdResolveId(s,BCD_ALIAS_BOOTMGR,&bootmgr);else s=nullptr;}~Direct(){if(s)BcdCloseStore(s);}
    ULONGLONG integer(const GUID& id,ULONG e,ULONGLONG def){BCD_VALUE v{};ULONGLONG r=def;if(s&&BcdGetElement(s,&id,e,&v)==ERROR_SUCCESS&&v.Format==BCD_FORMAT_INTEGER)r=v.Integer;BcdFreeValue(&v);return r;}
    bool boolean(const GUID& id,ULONG e){BCD_VALUE v{};bool r=s&&BcdGetElement(s,&id,e,&v)==ERROR_SUCCESS&&v.Format==BCD_FORMAT_BOOLEAN&&v.Boolean;BcdFreeValue(&v);return r;}};
void boot(){
    BootConfig orig;step(L"read boot store",[&]{orig=readBootConfig();check(!orig.entries.empty(),L"boot store "+orig.store+L": "+std::to_wstring(orig.entries.size())+L" entries, timeout "+std::to_wstring(orig.timeout));});
    if(orig.entries.empty())return;size_t k=0;for(size_t i=0;i<orig.entries.size();++i)if(IsEqualGUID(orig.entries[i].id,orig.def))k=i;
    step(L"boot write",[&]{auto c=orig;c.timeout=orig.timeout==7?9:7;c.entries[k].safe=BCD_SAFEBOOT_MINIMAL;c.entries[k].quiet=!orig.entries[k].quiet;c.entries[k].bootlog=true;
        check(writeBootConfig(c),L"msconfig Boot apply wrote the store");Direct d;auto id=c.entries[k].id;
        check(d.integer(d.bootmgr,BCDE_BOOTMGR_TIMEOUT,0)==c.timeout,L"timeout "+std::to_wstring(c.timeout)+L" read back from a second store handle");
        check(d.integer(id,BCDE_OSLOADER_SAFEBOOT,~0ull)==BCD_SAFEBOOT_MINIMAL,L"safeboot minimal read back");
        check(d.boolean(id,BCDE_OSLOADER_QUIETBOOT)==c.entries[k].quiet&&d.boolean(id,BCDE_OSLOADER_BOOTLOG),L"no GUI boot / boot log read back");});
    step(L"boot restore",[&]{writeBootConfig(orig);Direct d;auto id=orig.entries[k].id;
        check(d.integer(d.bootmgr,BCDE_BOOTMGR_TIMEOUT,0)==orig.timeout&&d.integer(id,BCDE_OSLOADER_SAFEBOOT,~0ull)==orig.entries[k].safe&&d.boolean(id,BCDE_OSLOADER_BOOTLOG)==orig.entries[k].bootlog,L"boot store restored");});
}
// msconfig-legacy: the desktop/server choice changes the registry on Apply only; the value is put back.
// msconfig-texts: every page, string and tool has its text in English and in Spanish.
struct ProductType{bool present;DWORD value;};
ProductType productType(){DWORD v=0,n=sizeof(v);bool ok=RegGetValueW(HKEY_LOCAL_MACHINE,L"SYSTEM\\CurrentControlSet\\Control\\ReactOS\\Settings\\Version",L"ReportAsWorkstation",RRF_RT_REG_DWORD,nullptr,&v,&n)==ERROR_SUCCESS;return {ok,v};}
void msconfigLegacy(){step(L"Legacy page",[&]{
    auto before=productType();bool desktop=reportedAsWorkstation();
    if(before.present)check(desktop==(before.value!=0),L"the choice is the registry value");
    HWND page=CreateDialogParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(27),GetDesktopWindow(),msconfigLegacyPage,0);check(page!=nullptr,L"page created");if(!page)return;
    int on=desktop?2701:2702,other=desktop?2702:2701;
    check(IsDlgButtonChecked(page,on)==BST_CHECKED&&IsDlgButtonChecked(page,other)!=BST_CHECKED,L"the page shows the choice");
    SendDlgItemMessageW(page,other,BM_CLICK,0,0);
    check(IsDlgButtonChecked(page,other)==BST_CHECKED&&IsDlgButtonChecked(page,on)!=BST_CHECKED,L"a click selects one choice only");
    auto touched=productType();check(touched.present==before.present&&touched.value==before.value,L"nothing is written before Apply");
    PSHNOTIFY n{};n.hdr.code=PSN_APPLY;SendMessageW(page,WM_NOTIFY,0,LPARAM(&n));auto after=productType();
    check(after.present&&after.value==DWORD(!desktop),L"Apply writes the other choice");check(reportedAsWorkstation()==!desktop,L"and it reads back");
    DestroyWindow(page);
    if(before.present)reportAsWorkstation(before.value!=0);else RegDeleteKeyValueW(HKEY_LOCAL_MACHINE,L"SYSTEM\\CurrentControlSet\\Control\\ReactOS\\Settings\\Version",L"ReportAsWorkstation");
    auto last=productType();check(last.present==before.present&&last.value==before.value,L"value put back");
});}
INT_PTR CALLBACK noDialogMessages(HWND,UINT,WPARAM,LPARAM){return FALSE;}
void msconfigTexts(){
    auto module=GetModuleHandleW(nullptr);const std::pair<const wchar_t*,WORD> langs[]={{L"English",MAKELANGID(LANG_ENGLISH,SUBLANG_ENGLISH_US)},{L"Spanish",MAKELANGID(LANG_SPANISH,SUBLANG_NEUTRAL)}};
    for(auto& [name,lang]:langs){Text missing;
        for(int id=20;id<=28;++id)if(!FindResourceExW(module,RT_DIALOG,MAKEINTRESOURCEW(id),lang))missing+=L" dialog "+std::to_wstring(id);
        auto text=[&](int id){auto r=FindResourceExW(module,RT_STRING,MAKEINTRESOURCEW(id/16+1),lang);auto p=r?static_cast<const WORD*>(LockResource(LoadResource(module,r))):nullptr;if(p)for(int i=id%16;i>0;--i)p+=1+*p;return p&&*p;};
        for(int id=IDS_MSCONFIG_CAPTION;id<=IDS_MSCONFIG_LICENCE_MISSING;++id)if(!text(id))missing+=L" string "+std::to_wstring(id);
        for(int id=IDS_MSCONFIG_TOOL;id<IDS_MSCONFIG_TOOL+34;++id)if(!text(id))missing+=L" tool text "+std::to_wstring(id);
        check(missing.empty(),Text(name)+L" is complete"+missing);
        for(auto [dialog,first,second]:{std::array{20,2001,2002},std::array{20,2002,2003},std::array{20,2003,2001},std::array{27,2701,2702},std::array{27,2702,2701}}){
            auto r=FindResourceExW(module,RT_DIALOG,MAKEINTRESOURCEW(dialog),lang);
            HWND page=r?CreateDialogIndirectParamW(module,static_cast<LPCDLGTEMPLATEW>(LockResource(LoadResource(module,r))),GetDesktopWindow(),noDialogMessages,0):nullptr;
            // The group walk also returns texts; the arrow keys skip them.
            HWND from=page?GetDlgItem(page,first):nullptr,next=from;
            if(from)do next=GetNextDlgGroupItem(page,next,FALSE);while(next&&next!=from&&(SendMessageW(next,WM_GETDLGCODE,0,0)&DLGC_STATIC));
            check(from&&next==GetDlgItem(page,second),Text(name)+L" radio group of control "+std::to_wstring(first));
            if(page)DestroyWindow(page);}}
}
// msconfig-service <name>: Services tab disable records the startup type; enable restores it.
// reboot-apply / reboot-verify: msconfig General Selective startup (services off) and the Boot timeout,
// applied before a reboot and read back after it (two boots of one disk, CI_KEEP_COPY / CI_USE_COPY).
const wchar_t StateFile[]=L"C:\\ProgramData\\mrops-reboot.txt";
const wchar_t Record[]=L"SOFTWARE\\Microsoft\\Shared Tools\\MSConfig\\services";
std::vector<std::pair<Text,DWORD>> recorded(){
    std::vector<std::pair<Text,DWORD>> out;HKEY k=nullptr;if(RegOpenKeyExW(HKEY_LOCAL_MACHINE,Record,0,KEY_READ,&k)!=ERROR_SUCCESS)return out;
    for(DWORD i=0;i<4096;++i){wchar_t name[256]{};DWORD n=256,type=0,v=0,sz=sizeof(v);if(RegEnumValueW(k,i,name,&n,nullptr,&type,reinterpret_cast<BYTE*>(&v),&sz)!=ERROR_SUCCESS)break;if(type==REG_DWORD)out.push_back({name,v});}
    RegCloseKey(k);return out;}
DWORD msconfigState(const wchar_t* name){DWORD v=~0u,s=sizeof(v);RegGetValueW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\Microsoft\\Shared Tools\\MSConfig",name,RRF_RT_REG_DWORD,nullptr,&v,&s);return v;}
int startupApproved(HKEY root,const Text& value){BYTE b[12]{};DWORD n=sizeof(b);
    if(RegGetValueW(root,L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run",value.c_str(),RRF_RT_REG_BINARY,nullptr,b,&n)!=ERROR_SUCCESS)return -1;return b[0];}
std::vector<Text> runValues(HKEY root){std::vector<Text> out;HKEY k=nullptr;if(RegOpenKeyExW(root,L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",0,KEY_READ,&k)!=ERROR_SUCCESS)return out;
    for(DWORD i=0;i<1024;++i){wchar_t n[256]{};DWORD c=256;if(RegEnumValueW(k,i,n,&c,nullptr,nullptr,nullptr,nullptr)!=ERROR_SUCCESS)break;out.push_back(n);}RegCloseKey(k);return out;}
void rebootApply(){
    step(L"selective startup",[&]{check(recorded().empty(),L"no msconfig service record before the test");
        applyStartupSelection(2,false,true);auto r=recorded();size_t disabled=0;for(auto& [n,v]:r)if(raw(n).start==SERVICE_DISABLED)++disabled;
        check(!r.empty()&&disabled==r.size()&&msconfigState(L"StartupMode")==2&&msconfigState(L"LoadServices")==0,
              L"Selective startup, Load system services off: "+std::to_wstring(r.size())+L" automatic services DISABLED and recorded, StartupMode 2");});
    step(L"startup items",[&]{size_t total=0,off=0,on=0;std::vector<std::pair<HKEY,Text>> items;for(HKEY root:{HKEY_LOCAL_MACHINE,HKEY_CURRENT_USER})for(auto& v:runValues(root))items.push_back({root,v});
        applyStartupSelection(2,false,false);for(auto& [r,v]:items)off+=startupApproved(r,v)==3;applyStartupSelection(2,false,true);for(auto& [r,v]:items)on+=startupApproved(r,v)==2;total=items.size();
        check(total&&off==total&&on==total,L"Load startup items off/on -> StartupApproved\\Run 03/02 for "+std::to_wstring(total)+L" HKLM+HKCU Run items (explorer startup.cpp honours it)");});
    step(L"boot timeout",[&]{auto c=readBootConfig();ULONGLONG orig=c.timeout;c.timeout=orig==7?9:7;writeBootConfig(c);
        FILE* f=_wfopen(StateFile,L"w");if(f){fwprintf(f,L"%llu %llu\n",orig,c.timeout);fclose(f);}check(f!=nullptr,L"boot timeout "+std::to_wstring(c.timeout)+L" written (was "+std::to_wstring(orig)+L"), state saved for the next boot");});
}
void rebootVerify(){
    auto r=recorded();
    step(L"services after reboot",[&]{size_t stopped=0,disabled=0;Text running;for(auto& [n,v]:r){auto x=raw(n);disabled+=x.start==SERVICE_DISABLED;if(x.state==SERVICE_STOPPED)++stopped;else if(running.empty())running=n;}
        check(!r.empty()&&disabled==r.size()&&stopped==r.size()&&msconfigState(L"StartupMode")==2,
              L"after reboot: "+std::to_wstring(r.size())+L" recorded services still DISABLED and none started at boot"+(running.empty()?L"":L" (running: "+running+L")"));});
    ULONGLONG orig=0,set=0;FILE* f=_wfopen(StateFile,L"r");if(f){fwscanf(f,L"%llu %llu",&orig,&set);fclose(f);}
    step(L"boot after reboot",[&]{Direct d;check(f&&d.integer(d.bootmgr,BCDE_BOOTMGR_TIMEOUT,0)==set,L"after reboot: boot timeout "+std::to_wstring(set)+L" read from the boot store");});
    step(L"normal startup",[&]{applyStartupSelection(0,true,true);size_t ok=0;for(auto& [n,v]:r)ok+=raw(n).start==v;
        check(ok==r.size()&&recorded().empty()&&msconfigState(L"StartupMode")==0,L"Normal startup restores "+std::to_wstring(ok)+L"/"+std::to_wstring(r.size())+L" original startup types, record cleared");});
    step(L"boot restore",[&]{auto c=readBootConfig();c.timeout=orig;writeBootConfig(c);Direct d;check(f&&d.integer(d.bootmgr,BCDE_BOOTMGR_TIMEOUT,0)==orig,L"boot timeout restored to "+std::to_wstring(orig));});
    DeleteFileW(StateFile);
}
// device-props <instance|auto>: the property pages data equals CfgMgr32 and the driver key read directly.
void deviceProps(Text instance){
    if(instance==L"auto")instance=pickDevice();check(!instance.empty(),L"test device: "+instance);if(instance.empty())return;
    step(L"device properties",[&]{auto i=deviceInfo(instance);DEVINST d=0;check(CM_Locate_DevNodeW(&d,const_cast<DEVINSTID_W>(instance.c_str()),CM_LOCATE_DEVNODE_NORMAL)==CR_SUCCESS,L"devnode located");
        ULONG st=0,pr=0;CM_Get_DevNode_Status(&st,&pr,d,0);if(!(st&DN_HAS_PROBLEM))pr=0;
        check(i.problem==pr&&i.status==deviceStatusText(true,(st&DN_STARTED)!=0,pr)&&!i.name.empty()&&!i.classDescription.empty(),L"General: "+i.name+L" / "+i.classDescription+L" / \""+i.status+L"\" == CM_Get_DevNode_Status (problem "+std::to_wstring(pr)+L")");
        auto cmProp=[&](ULONG key){std::vector<Text> v;ULONG type=0,len=0;CM_Get_DevNode_Registry_PropertyW(d,key,&type,nullptr,&len,0);if(!len)return v;std::vector<BYTE> b(len+4);
            if(CM_Get_DevNode_Registry_PropertyW(d,key,&type,b.data(),&len,0)!=CR_SUCCESS)return v;auto s=reinterpret_cast<const wchar_t*>(b.data());
            if(type==REG_MULTI_SZ)for(;*s;s+=wcslen(s)+1)v.push_back(s);else if(*s)v.push_back(s);return v;};
        auto detail=[&](const wchar_t* n){for(auto& x:i.details)if(x.name==n)return x.values;return std::vector<Text>{};};
        auto hw=cmProp(CM_DRP_HARDWAREID);check(!hw.empty()&&detail(L"Hardware Ids")==hw,L"Details Hardware Ids == CM_DRP_HARDWAREID ("+std::to_wstring(hw.size())+L": "+(hw.empty()?Text{}:hw[0])+L")");
        auto svc=cmProp(CM_DRP_SERVICE);check(i.service==(svc.empty()?Text{}:svc[0]),L"Driver Service == CM_DRP_SERVICE ("+i.service+L")");
        auto drv=cmProp(CM_DRP_DRIVER);Text key=L"SYSTEM\\CurrentControlSet\\Control\\Class\\"+(drv.empty()?Text{}:drv[0]);wchar_t prov[256]{},ver[64]{};DWORD a=sizeof(prov),b=sizeof(ver);
        RegGetValueW(HKEY_LOCAL_MACHINE,key.c_str(),L"ProviderName",RRF_RT_REG_SZ,nullptr,prov,&a);RegGetValueW(HKEY_LOCAL_MACHINE,key.c_str(),L"DriverVersion",RRF_RT_REG_SZ,nullptr,ver,&b);
        check(!drv.empty()&&i.provider==prov&&i.driverVersion==ver,L"Driver Provider/Version == Control\\Class\\"+(drv.empty()?Text{}:drv[0])+L" ("+i.provider+L", "+i.driverVersion+L")");
        Text io;for(auto& [t,v]:i.resources)if(t==L"I/O Range"&&io.empty())io=v;bool irq=false;for(auto& [t,v]:i.resources)irq|=t==L"IRQ";
        Text want=instance.find(L"PNP0400")!=Text::npos?L"0378":instance.find(L"PNP0501")!=Text::npos?L"03F8":L"";
        check(!i.resources.empty()&&(want.empty()||(io.compare(0,4,want)==0&&irq)),L"Resources ("+i.resourceSource+L"): "+std::to_wstring(i.resources.size())+L" entries, I/O "+io+(want.empty()?Text{}:L", expected "+want+L"-range + IRQ on the QEMU board"));});
    step(L"properties track disable",[&]{setDeviceEnabled(instance,false);auto i=deviceInfo(instance);check(i.problem==CM_PROB_DISABLED&&i.status==L"This device is disabled. (Code 22)",L"General after disable: \""+i.status+L"\"");
        setDeviceEnabled(instance,true);auto j=deviceInfo(instance);check(j.problem!=CM_PROB_DISABLED,L"General after enable: \""+j.status+L"\"");});
}
// apppaths: an HKCU App Paths entry for taskmgr.exe does not redirect the msconfig launch (til-audit row).
void appPaths(){const wchar_t* key=L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\taskmgr.exe";wchar_t sys[MAX_PATH]{};GetSystemDirectoryW(sys,MAX_PATH);
    Text planted=Text(sys)+L"\\cmd.exe";HKEY k=nullptr;bool set=RegCreateKeyExW(HKEY_CURRENT_USER,key,0,nullptr,0,KEY_SET_VALUE,nullptr,&k,nullptr)==ERROR_SUCCESS&&
        RegSetValueExW(k,nullptr,0,REG_SZ,reinterpret_cast<const BYTE*>(planted.c_str()),DWORD((planted.size()+1)*sizeof(wchar_t)))==ERROR_SUCCESS;if(k)RegCloseKey(k);
    check(set,L"HKCU App Paths\\taskmgr.exe -> "+planted+L" planted");Text image;HANDLE p=nullptr;DWORD e=startSystemTool(L"taskmgr.exe",L"",&image,&p);
    if(p){TerminateProcess(p,0);CloseHandle(p);}RegDeleteTreeW(HKEY_CURRENT_USER,key);
    check(!e&&!_wcsicmp(image.c_str(),(Text(sys)+L"\\taskmgr.exe").c_str()),L"Startup > Open Task Manager started "+image+L" (error "+std::to_wstring(e)+L"), not the App Paths target");
}
// service-props <name>: the property pages data equals the service registry key and SCM status read directly.
std::vector<Text> regMulti(const Text& key,const wchar_t* value){std::vector<Text> out;wchar_t b[4096]{};DWORD n=sizeof(b)-4;
    if(RegGetValueW(HKEY_LOCAL_MACHINE,key.c_str(),value,RRF_RT_REG_MULTI_SZ,nullptr,b,&n)==ERROR_SUCCESS)for(auto p=b;*p;p+=wcslen(p)+1)out.push_back(p);return out;}
void serviceProps(const Text& name){Target t;Text key=L"SYSTEM\\CurrentControlSet\\Services\\"+name;
    step(L"service properties",[&]{auto d=serviceDetail(t,name);auto x=raw(name);
        // QueryServiceConfig returns a Win32 path; the registry may hold %SystemRoot%, \SystemRoot\ or system32\ forms
        wchar_t img[1024]{},full[1024]{},windir[MAX_PATH]{};DWORD n=sizeof(img);
        RegGetValueW(HKEY_LOCAL_MACHINE,key.c_str(),L"ImagePath",RRF_RT_REG_SZ|RRF_RT_REG_EXPAND_SZ|RRF_NOEXPAND,nullptr,img,&n);
        ExpandEnvironmentStringsW(img,full,1024);GetWindowsDirectoryW(windir,MAX_PATH);Text reg=full;
        if(!_wcsnicmp(reg.c_str(),L"\\SystemRoot\\",12))reg=Text(windir)+reg.substr(11);else if(!_wcsnicmp(reg.c_str(),L"system32\\",9))reg=Text(windir)+L"\\"+reg;
        check(!_wcsicmp(d.path.c_str(),reg.c_str()),L"General path == registry ImagePath ("+d.path+L" | registry "+Text(img)+L")");
        check(d.state==x.state&&d.config.startType==x.start&&!_wcsicmp(d.config.account.c_str(),x.account.c_str()),L"General status/startup, Log On account == SCM ("+std::to_wstring(d.state)+L", "+std::to_wstring(x.start)+L", "+d.config.account+L")");
        std::vector<Text> deps;for(auto& v:regMulti(key,L"DependOnService"))deps.push_back(v);for(auto& v:regMulti(key,L"DependOnGroup"))deps.push_back(v+L" (group)");
        auto sorted=[](std::vector<Text> v){for(auto& s:v)for(auto& c:s)c=towlower(c);std::sort(v.begin(),v.end());return v;};
        check(sorted(d.dependsOn)==sorted(deps),L"Dependencies: depends on "+std::to_wstring(d.dependsOn.size())+L" == DependOnService/DependOnGroup");
        std::vector<Text> dependents;HKEY svc=nullptr;if(RegOpenKeyExW(HKEY_LOCAL_MACHINE,L"SYSTEM\\CurrentControlSet\\Services",0,KEY_READ,&svc)==ERROR_SUCCESS){
            for(DWORD i=0;;++i){wchar_t sub[256]{};DWORD c=256;if(RegEnumKeyExW(svc,i,sub,&c,nullptr,nullptr,nullptr,nullptr)!=ERROR_SUCCESS)break;
                for(auto& v:regMulti(Text(L"SYSTEM\\CurrentControlSet\\Services\\")+sub,L"DependOnService"))if(!_wcsicmp(v.c_str(),name.c_str())){dependents.push_back(sub);break;}}RegCloseKey(svc);}
        auto known=[&](const Text& s){try{raw(s);return true;}catch(const Failure&){return false;}};std::vector<Text> live;for(auto& s:dependents)if(known(s))live.push_back(s);
        check(sorted(d.dependents)==sorted(live),L"Dependencies: "+std::to_wstring(d.dependents.size())+L" dependents == services naming it in DependOnService ("+std::to_wstring(live.size())+L")");});
}
// device-hidden: Show hidden devices lists every devnode SetupDi knows, present or not.
void deviceHidden(){Target t;t.hiddenDevices=true;step(L"hidden devices",[&]{auto rows=inspect(Module::Devices,t,[]{return false;});Target p;auto present=inspect(Module::Devices,p,[]{return false;});
    HDEVINFO h=SetupDiGetClassDevsW(nullptr,nullptr,nullptr,DIGCF_ALLCLASSES);DWORD all=0;SP_DEVINFO_DATA d{sizeof(d)};while(SetupDiEnumDeviceInfo(h,all,&d))++all;SetupDiDestroyDeviceInfoList(h);
    size_t ghost=0;for(auto& r:rows)ghost+=r.name.find(L"(not connected)")!=Text::npos;
    check(rows.size()==all&&rows.size()==present.size()+ghost,L"Show hidden devices: "+std::to_wstring(rows.size())+L" rows == SetupDiGetClassDevs all ("+std::to_wstring(all)+L"), "+std::to_wstring(present.size())+L" present + "+std::to_wstring(ghost)+L" not connected");});}
// service-security: the Security page (QueryServiceObjectSecurity) == the descriptor services.exe stores in Services\<name>\Security.
void serviceSecurity(const Text& name){step(L"service security",[&]{auto d=serviceDetail(Target{},name);
    std::vector<BYTE> b(4096);DWORD n=DWORD(b.size());Text key=L"SYSTEM\\CurrentControlSet\\Services\\"+name+L"\\Security";
    LSTATUS e=RegGetValueW(HKEY_LOCAL_MACHINE,key.c_str(),L"Security",RRF_RT_REG_BINARY,nullptr,b.data(),&n);
    if(e!=ERROR_SUCCESS)throw Failure{L"Read "+key,DWORD(e),false};auto sd=PSECURITY_DESCRIPTOR(b.data());
    check(IsValidSecurityDescriptor(sd)!=FALSE&&!d.aces.empty(),L"Security page has "+std::to_wstring(d.aces.size())+L" entries; stored descriptor valid ("+std::to_wstring(n)+L" bytes)");
    BOOL present=FALSE,def=FALSE;PACL dacl=nullptr;GetSecurityDescriptorDacl(sd,&present,&dacl,&def);std::vector<Text> stored,shown;
    for(DWORD i=0;present&&dacl&&i<dacl->AceCount;++i){ACE_HEADER* a=nullptr;if(!GetAce(dacl,i,reinterpret_cast<void**>(&a))||(a->AceType!=ACCESS_ALLOWED_ACE_TYPE&&a->AceType!=ACCESS_DENIED_ACE_TYPE))continue;
        auto x=reinterpret_cast<ACCESS_ALLOWED_ACE*>(a);LPWSTR sid=nullptr;ConvertSidToStringSidW(&x->SidStart,&sid);wchar_t m[16];swprintf(m,16,L"%08lX",x->Mask);
        stored.push_back(Text(a->AceType==ACCESS_ALLOWED_ACE_TYPE?L"A;":L"D;")+(sid?sid:L"?")+L";"+m);if(sid)LocalFree(sid);}
    for(auto& a:d.aces){wchar_t m[16];swprintf(m,16,L"%08lX",a.mask);shown.push_back(Text(a.allow?L"A;":L"D;")+a.sid+L";"+m);}
    Text list;for(auto& v:shown)list+=(list.empty()?L"":L" ")+v;
    check(shown==stored,L"Security entries (type;SID;mask) == stored DACL in order: "+list);
    PSID owner=nullptr;GetSecurityDescriptorOwner(sd,&owner,&def);wchar_t on[256]{},od[256]{};DWORD a=256,b2=256;SID_NAME_USE use;Text want;
    if(owner&&LookupAccountSidW(nullptr,owner,on,&a,od,&b2,&use))want=*od?Text(od)+L"\\"+on:Text(on);
    check(!d.owner.empty()&&d.owner==want,L"Owner "+d.owner+L" == stored owner "+want);
    Text rights;for(auto& x:d.aces)rights+=(rights.empty()?L"":L"; ")+x.account+L": "+serviceRights(x.mask);
    auto shownAs=[&](const wchar_t* sid,DWORD mask){for(auto& x:d.aces)if(x.sid==sid&&x.allow)return (x.mask&mask)==mask;return false;};
    check(shownAs(L"S-1-5-32-544",SERVICE_ALL_ACCESS)&&!shownAs(L"S-1-5-18",SERVICE_ALL_ACCESS)&&shownAs(L"S-1-5-18",SERVICE_START|SERVICE_STOP)&&rights.find(L"Full control")!=Text::npos,
        L"Administrators full control, Local System start/stop without full control (Windows default): "+rights);});}
// device-connection: View > Devices by connection; the tree (CM_Get_Child/Sibling) and the rows (CM_Get_Parent) agree and cover SetupDi present.
void deviceConnection(){Target t;t.byConnection=true;step(L"devices by connection",[&]{auto rows=inspect(Module::Devices,t,[]{return false;});auto nav=navigation(*lookup(L"devmgmt"),t);
    HDEVINFO h=SetupDiGetClassDevsW(nullptr,nullptr,nullptr,DIGCF_ALLCLASSES|DIGCF_PRESENT);DWORD present=0;SP_DEVINFO_DATA d{sizeof(d)};while(SetupDiEnumDeviceInfo(h,present,&d))++present;SetupDiDestroyDeviceInfoList(h);
    size_t parented=0;for(auto& r:rows)parented+=!r.type.empty();
    check(rows.size()==present&&!nav.empty()&&!nav[0].category.empty(),L"rows "+std::to_wstring(rows.size())+L" == SetupDiGetClassDevs present ("+std::to_wstring(present)+L"), root "+(nav.empty()?Text{}:nav[0].category));
    size_t agree=0,nodes=nav.size()-1;Text bad;
    for(size_t i=1;i<nav.size();++i){auto r=std::find_if(rows.begin(),rows.end(),[&](const Row& x){return !_wcsicmp(x.value.c_str(),nav[i].category.c_str());});
        if(r!=rows.end()&&!_wcsicmp(r->type.c_str(),nav[nav[i].parent].category.c_str()))++agree;else if(bad.empty())bad=nav[i].category;}
    check(agree==nodes&&nodes==parented,L"tree nodes "+std::to_wstring(nodes)+L": parent in the tree == CM_Get_Parent of the row for "+std::to_wstring(agree)+L"; rows with a parent "+std::to_wstring(parented)+(bad.empty()?Text{}:L"; first mismatch "+bad));
    auto lpt=std::find_if(rows.begin(),rows.end(),[](const Row& x){return !_wcsicmp(x.value.c_str(),L"ACPI\\PNP0400\\1");});
    if(lpt!=rows.end()){Text chain=lpt->value;Text p=lpt->type;int hops=0;while(!p.empty()&&hops<16){chain+=L" <- "+p;auto up=std::find_if(rows.begin(),rows.end(),[&](const Row& x){return !_wcsicmp(x.value.c_str(),p.c_str());});p=up==rows.end()?Text{}:up->type;++hops;}
        check(chain.size()>lpt->value.size()&&chain.find(nav[0].category)!=Text::npos,L"parallel port reaches the root: "+chain);}});}
// share-perms: Share Permissions writes == the descriptor srvsvc stores in LanmanServer\Shares\Security; Stop sharing removes the share.
void sharePerms(){step(L"share permissions",[&]{wchar_t dir[MAX_PATH]{};GetWindowsDirectoryW(dir,MAX_PATH);Text folder=Text(dir).substr(0,3)+L"OrosiShareTest";CreateDirectoryW(folder.c_str(),nullptr);
    Text name=L"OrosiShareTest";SHARE_INFO_2 add{};add.shi2_netname=name.data();add.shi2_type=STYPE_DISKTREE;add.shi2_path=folder.data();add.shi2_max_uses=DWORD(-1);DWORD parm=0;
    NetShareDel(nullptr,name.data(),0);DWORD rc=NetShareAdd(nullptr,2,reinterpret_cast<LPBYTE>(&add),&parm);if(rc!=NERR_Success)throw Failure{L"NetShareAdd test share",rc,false};
    auto initial=sharePermissions(Target{},name);check(initial.defaulted&&initial.aces.size()==1&&shareRights(initial.aces[0].mask)==L"Full Control",L"new share without a descriptor shows Everyone Full Control (no share-level restriction, as on Windows)");
    std::vector<ShareAce> want{{L"Everyone",L"S-1-1-0",true,0x1200A9},{L"Administrators",L"S-1-5-32-544",true,0x1F01FF},{L"Guests",L"S-1-5-32-546",false,0x1301BF}};
    setSharePermissions(Target{},name,want);
    std::vector<BYTE> b(4096);DWORD n=DWORD(b.size());LSTATUS e=RegGetValueW(HKEY_LOCAL_MACHINE,L"SYSTEM\\CurrentControlSet\\Services\\LanmanServer\\Shares\\Security",name.c_str(),RRF_RT_REG_BINARY,nullptr,b.data(),&n);
    std::vector<Text> stored;if(e==ERROR_SUCCESS&&IsValidSecurityDescriptor(b.data())){BOOL present=FALSE,def=FALSE;PACL dacl=nullptr;GetSecurityDescriptorDacl(b.data(),&present,&dacl,&def);
        for(DWORD i=0;present&&dacl&&i<dacl->AceCount;++i){ACE_HEADER* a=nullptr;if(!GetAce(dacl,i,reinterpret_cast<void**>(&a)))continue;auto x=reinterpret_cast<ACCESS_ALLOWED_ACE*>(a);
            LPWSTR sid=nullptr;ConvertSidToStringSidW(&x->SidStart,&sid);wchar_t m[16];swprintf(m,16,L"%08lX",x->Mask);stored.push_back(Text(a->AceType==ACCESS_DENIED_ACE_TYPE?L"D;":L"A;")+(sid?sid:L"?")+L";"+m);if(sid)LocalFree(sid);}}
    Text list;for(auto& v:stored)list+=(list.empty()?L"":L" ")+v;
    check(stored==std::vector<Text>{L"D;S-1-5-32-546;001301BF",L"A;S-1-1-0;001200A9",L"A;S-1-5-32-544;001F01FF"},L"stored descriptor (registry) == written entries, deny first: "+list);
    auto back=sharePermissions(Target{},name);Text shown;for(auto& a:back.aces)shown+=(shown.empty()?L"":L"; ")+a.account+L" "+(a.allow?L"Allow ":L"Deny ")+shareRights(a.mask);
    check(!back.defaulted&&back.aces.size()==3&&!back.aces[0].allow&&shareRights(back.aces[2].mask)==L"Full Control",L"dialog reads it back: "+shown);
    stopSharing(Target{},name);LPBYTE gone=nullptr;rc=NetShareGetInfo(nullptr,name.data(),1,&gone);if(gone)NetApiBufferFree(gone);
    n=DWORD(b.size());e=RegGetValueW(HKEY_LOCAL_MACHINE,L"SYSTEM\\CurrentControlSet\\Services\\LanmanServer\\Shares",name.c_str(),RRF_RT_ANY,nullptr,b.data(),&n);
    check(rc==NERR_NetNameNotFound&&e==ERROR_FILE_NOT_FOUND,L"Stop sharing: NetShareGetInfo "+std::to_wstring(rc)+L", Shares registry value "+std::to_wstring(e));
    DWORD code=0;try{stopSharing(Target{},L"IPC$");}catch(const Failure& f){code=f.code;}
    check(code==ERROR_ACCESS_DENIED,L"Stop sharing IPC$ refused ("+std::to_wstring(code)+L")");RemoveDirectoryW(folder.c_str());});}
// cert-pfx: Delete / Export PFX / Import PFX on a disposable self-signed certificate in Current User\MY; the
// readback is the registry store (HKCU\Software\Microsoft\SystemCertificates\MY\Certificates\<SHA-1>) and a fresh PFX parse.
void certPfx(){step(L"certificates pfx",[&]{
    wchar_t container[64];swprintf(container,64,L"OrosiPfxTest%lu",GetTickCount());HCRYPTPROV prov=0;HCRYPTKEY key=0;
    if(!CryptAcquireContextW(&prov,container,MS_ENHANCED_PROV_W,PROV_RSA_FULL,CRYPT_NEWKEYSET))throw Failure{L"Create test key container",GetLastError(),false};
    if(!CryptGenKey(prov,AT_KEYEXCHANGE,(2048u<<16)|CRYPT_EXPORTABLE,&key))throw Failure{L"Generate test key",GetLastError(),false};CryptDestroyKey(key);CryptReleaseContext(prov,0);
    BYTE name[256];DWORD nn=sizeof(name);if(!CertStrToNameW(X509_ASN_ENCODING,L"CN=Orosi PFX test",CERT_X500_NAME_STR,nullptr,name,&nn,nullptr))throw Failure{L"Encode test subject",GetLastError(),false};
    CERT_NAME_BLOB subject{nn,name};CRYPT_KEY_PROV_INFO kpi{container,const_cast<LPWSTR>(MS_ENHANCED_PROV_W),PROV_RSA_FULL,0,0,nullptr,AT_KEYEXCHANGE};
    PCCERT_CONTEXT self=CertCreateSelfSignCertificate(0,&subject,0,&kpi,nullptr,nullptr,nullptr,nullptr);if(!self)throw Failure{L"Create self-signed test certificate",GetLastError(),false};
    HCERTSTORE my=CertOpenStore(CERT_STORE_PROV_SYSTEM_W,0,0,CERT_SYSTEM_STORE_CURRENT_USER,L"MY");
    BYTE sha1[20];DWORD hn=20;CertGetCertificateContextProperty(self,CERT_SHA1_HASH_PROP_ID,sha1,&hn);
    bool added=my&&CertAddCertificateContextToStore(my,self,CERT_STORE_ADD_REPLACE_EXISTING,nullptr);CertFreeCertificateContext(self);if(my)CertCloseStore(my,0);
    if(!added)throw Failure{L"Add test certificate to MY",GetLastError(),false};
    Text hex;for(DWORD i=0;i<hn;++i){wchar_t b[3];swprintf(b,3,L"%02X",sha1[i]);hex+=b;}Text regKey=L"Software\\Microsoft\\SystemCertificates\\MY\\Certificates\\"+hex;
    auto inRegistry=[&]{HKEY k=nullptr;bool ok=RegOpenKeyExW(HKEY_CURRENT_USER,regKey.c_str(),0,KEY_READ,&k)==ERROR_SUCCESS;if(k)RegCloseKey(k);return ok;};
    Row row{L"Orosi PFX test",L"MY",L"Orosi PFX test",std::vector<BYTE>(sha1,sha1+hn)};
    check(inRegistry()&&certificateHasKey(Target{},row),L"test certificate "+hex+L" in the MY registry store with its private key");
    wchar_t tmp[MAX_PATH];GetTempPathW(MAX_PATH,tmp);Text pfx=Text(tmp)+L"orosi-pfx-test.pfx";const Text pass=L"Orosi-pfx-1";
    OutputDebugStringW(L"CERTPFX export\n");exportPfx(Target{},row,pfx,pass,true);OutputDebugStringW(L"CERTPFX exported\n");
    std::vector<BYTE> bytes;{HANDLE f=CreateFileW(pfx.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);if(f!=INVALID_HANDLE_VALUE){bytes.resize(GetFileSize(f,nullptr));DWORD r=0;ReadFile(f,bytes.data(),DWORD(bytes.size()),&r,nullptr);CloseHandle(f);}}
    CRYPT_DATA_BLOB blob{DWORD(bytes.size()),bytes.data()};HCERTSTORE parsed=bytes.empty()?nullptr:PFXImportCertStore(&blob,pass.c_str(),PKCS12_NO_PERSIST_KEY);bool same=false,withKey=false;
    if(parsed){CRYPT_HASH_BLOB hb{hn,sha1};PCCERT_CONTEXT c=CertFindCertificateInStore(parsed,X509_ASN_ENCODING,0,CERT_FIND_HASH,&hb,nullptr);same=c!=nullptr;
        DWORD n=0;withKey=c&&(CertGetCertificateContextProperty(c,CERT_KEY_PROV_INFO_PROP_ID,nullptr,&n)||CertGetCertificateContextProperty(c,CERT_KEY_CONTEXT_PROP_ID,nullptr,&n));if(c)CertFreeCertificateContext(c);CertCloseStore(parsed,0);}
    check(PFXIsPFXBlob(&blob)&&same&&withKey,L"Export PFX: "+std::to_wstring(bytes.size())+L" bytes, a fresh parse holds the same certificate (SHA-1) with a private key");
    OutputDebugStringW(L"CERTPFX delete\n");deleteCertificate(Target{},row);
    check(!inRegistry(),L"Delete: the certificate's registry key is gone");
    OutputDebugStringW(L"CERTPFX badpass\n");DWORD code=0;try{importPfx(Target{},L"MY",pfx,L"wrong-password");}catch(const Failure& f){code=f.code;}
    check(code!=0&&!inRegistry(),L"Import PFX with a wrong password refused ("+std::to_wstring(code)+L"), nothing added");
    OutputDebugStringW(L"CERTPFX import\n");size_t n=importPfx(Target{},L"MY",pfx,pass);
    check(n==1&&inRegistry()&&certificateHasKey(Target{},row),L"Import PFX: "+std::to_wstring(n)+L" certificate back in the MY registry store, with its private key");
    // exportability: a default import is non-exportable (as the Windows wizard); the user can opt in
    Text pfx2=Text(tmp)+L"orosi-pfx-test2.pfx";DeleteFileW(pfx2.c_str());DWORD refused=0;
    try{exportPfx(Target{},row,pfx2,pass,true);}catch(const Failure& f){refused=f.code;}
    check(refused!=0&&GetFileAttributesW(pfx2.c_str())==INVALID_FILE_ATTRIBUTES,L"after a default import the key is not exportable: export with key refused (0x"+[&]{wchar_t b[16];swprintf(b,16,L"%08lX",refused);return Text(b);}()+L"), no PFX written");
    deleteCertificate(Target{},row);n=importPfx(Target{},L"MY",pfx,pass,true);exportPfx(Target{},row,pfx2,pass,true);
    check(n==1&&GetFileAttributesW(pfx2.c_str())!=INVALID_FILE_ATTRIBUTES,L"import with \"Mark this key as exportable\": export with key works again");DeleteFileW(pfx2.c_str());
    {   // a key generated without CRYPT_EXPORTABLE stays inside the CSP through the PROV_INFO fallback
        wchar_t c2[64];swprintf(c2,64,L"OrosiPfxNoExp%lu",GetTickCount());HCRYPTPROV p2=0;HCRYPTKEY k2=0;
        if(!CryptAcquireContextW(&p2,c2,MS_ENHANCED_PROV_W,PROV_RSA_FULL,CRYPT_NEWKEYSET)||!CryptGenKey(p2,AT_KEYEXCHANGE,2048u<<16,&k2))throw Failure{L"Create non-exportable test key",GetLastError(),false};
        CryptDestroyKey(k2);CryptReleaseContext(p2,0);
        BYTE nm2[256];DWORD n2=sizeof(nm2);CertStrToNameW(X509_ASN_ENCODING,L"CN=Orosi PFX non-exportable",CERT_X500_NAME_STR,nullptr,nm2,&n2,nullptr);CERT_NAME_BLOB s2{n2,nm2};
        CRYPT_KEY_PROV_INFO kp2{c2,const_cast<LPWSTR>(MS_ENHANCED_PROV_W),PROV_RSA_FULL,0,0,nullptr,AT_KEYEXCHANGE};
        PCCERT_CONTEXT c=CertCreateSelfSignCertificate(0,&s2,0,&kp2,nullptr,nullptr,nullptr,nullptr);if(!c)throw Failure{L"Create non-exportable test certificate",GetLastError(),false};
        BYTE h2[20];DWORD hl=20;CertGetCertificateContextProperty(c,CERT_SHA1_HASH_PROP_ID,h2,&hl);HCERTSTORE s=CertOpenStore(CERT_STORE_PROV_SYSTEM_W,0,0,CERT_SYSTEM_STORE_CURRENT_USER,L"MY");
        if(s){CertAddCertificateContextToStore(s,c,CERT_STORE_ADD_REPLACE_EXISTING,nullptr);CertCloseStore(s,0);}CertFreeCertificateContext(c);
        Row r2{L"Orosi PFX non-exportable",L"MY",L"",std::vector<BYTE>(h2,h2+hl)};DWORD e2=0;
        try{exportPfx(Target{},r2,pfx2,pass,true);}catch(const Failure& f){e2=f.code;}
        check(certificateHasKey(Target{},r2)&&e2!=0&&GetFileAttributesW(pfx2.c_str())==INVALID_FILE_ATTRIBUTES,L"key created without CRYPT_EXPORTABLE: export with key refused (0x"+[&]{wchar_t b[16];swprintf(b,16,L"%08lX",e2);return Text(b);}()+L"), no PFX written");
        deleteCertificate(Target{},r2);CryptAcquireContextW(&p2,c2,MS_ENHANCED_PROV_W,PROV_RSA_FULL,CRYPT_DELETEKEYSET);}
    deleteCertificate(Target{},row);DeleteFileW(pfx.c_str());CryptAcquireContextW(&prov,container,MS_ENHANCED_PROV_W,PROV_RSA_FULL,CRYPT_DELETEKEYSET);
    check(!inRegistry(),L"cleanup: test certificate removed");});}
// wmi-setsd: __SystemSecurity.GetSD answers; SetSD fails with WBEM_E_NOT_SUPPORTED instead of reporting a write that never happens.
void wmiSetSd(){step(L"wmi setsd",[&]{
    CoInitializeEx(nullptr,COINIT_MULTITHREADED);IWbemLocator* loc=nullptr;IWbemServices* svc=nullptr;
    HRESULT hr=CoCreateInstance(CLSID_WbemLocator,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&loc));
    BSTR ns=SysAllocString(L"ROOT\\CIMV2");if(SUCCEEDED(hr))hr=loc->ConnectServer(ns,nullptr,nullptr,nullptr,0,nullptr,nullptr,&svc);SysFreeString(ns);
    if(FAILED(hr))throw Failure{L"Connect ROOT\\CIMV2",DWORD(hr),false};
    BSTR cls=SysAllocString(L"__SystemSecurity"),get=SysAllocString(L"GetSD"),set=SysAllocString(L"SetSD");IWbemClassObject* out=nullptr;
    hr=svc->ExecMethod(cls,get,0,nullptr,nullptr,&out,nullptr);VARIANT sd;VariantInit(&sd);bool haveSd=SUCCEEDED(hr)&&out&&SUCCEEDED(out->Get(L"SD",0,&sd,nullptr,nullptr))&&sd.vt==(VT_ARRAY|VT_UI1);
    if(out)out->Release();check(haveSd,L"GetSD returns a descriptor (hr 0x"+std::to_wstring(hr)+L")");
    IWbemClassObject *klass=nullptr,*inDef=nullptr,*in=nullptr;out=nullptr;HRESULT setHr=E_FAIL;
    if(SUCCEEDED(svc->GetObject(cls,0,nullptr,&klass,nullptr))&&SUCCEEDED(klass->GetMethod(L"SetSD",0,&inDef,nullptr))&&inDef&&SUCCEEDED(inDef->SpawnInstance(0,&in))){
        in->Put(L"SD",0,&sd,0);setHr=svc->ExecMethod(cls,set,0,nullptr,in,&out,nullptr);}
    check(setHr==WBEM_E_NOT_SUPPORTED&&!out,L"SetSD refused with WBEM_E_NOT_SUPPORTED (hr 0x"+[&]{wchar_t b[16];swprintf(b,16,L"%08lX",ULONG(setHr));return Text(b);}()+L"), no success result");
    if(out)out->Release();if(in)in->Release();if(inDef)inDef->Release();if(klass)klass->Release();VariantClear(&sd);
    SysFreeString(cls);SysFreeString(get);SysFreeString(set);svc->Release();loc->Release();});}
// manifest: each entry point carries the Windows 11 execution level (read from its RT_MANIFEST).
void manifests(){wchar_t sys[MAX_PATH]{};GetSystemDirectoryW(sys,MAX_PATH);
    const std::pair<const wchar_t*,const wchar_t*> want[]={{L"mmc.exe",L"highestAvailable"},{L"eventvwr.exe",L"highestAvailable"},{L"perfmon.exe",L"highestAvailable"},{L"msinfo32.exe",L"asInvoker"},{L"msconfig.exe",L"requireAdministrator"}};
    for(auto& [exe,level]:want){Text path=Text(sys)+L"\\"+exe;HMODULE m=LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_AS_DATAFILE|LOAD_LIBRARY_AS_IMAGE_RESOURCE);std::string xml;
        if(m){if(auto r=FindResourceW(m,MAKEINTRESOURCEW(1),RT_MANIFEST)){auto d=static_cast<const char*>(LockResource(LoadResource(m,r)));if(d)xml.assign(d,SizeofResource(m,r));}FreeLibrary(m);}
        std::string l(level,level+wcslen(level));bool ok=xml.find("level=\""+l+"\"")!=std::string::npos&&(l=="asInvoker"||xml.find("autoElevate")!=std::string::npos);
        check(ok,Text(exe)+L" manifest requestedExecutionLevel "+level+(l=="asInvoker"?L"":L" + autoElevate"));}
}
void msconfigService(const Text& name){
    Raw orig;step(L"read",[&]{orig=raw(name);});Text key=L"SOFTWARE\\Microsoft\\Shared Tools\\MSConfig\\services";
    step(L"msconfig disable",[&]{msconfigDisableService(name);DWORD v=0,sz=sizeof(v);bool rec=RegGetValueW(HKEY_LOCAL_MACHINE,key.c_str(),name.c_str(),RRF_RT_REG_DWORD,nullptr,&v,&sz)==ERROR_SUCCESS;
        check(raw(name).start==SERVICE_DISABLED&&rec&&v==orig.start,L"Services tab uncheck -> SCM DISABLED, original "+std::to_wstring(orig.start)+L" recorded under MSConfig\\services");});
    step(L"msconfig restore",[&]{msconfigRestoreService(name);DWORD v=0,sz=sizeof(v);bool rec=RegGetValueW(HKEY_LOCAL_MACHINE,key.c_str(),name.c_str(),RRF_RT_REG_DWORD,nullptr,&v,&sz)==ERROR_SUCCESS;
        check(raw(name).start==orig.start&&!rec,L"Services tab check -> SCM start type restored, record removed");});
}
}
// task-model: Create Task / Properties definition -> XML -> definition, then registered, read back from the scheduler and deleted.
TaskModel sampleTask(){TaskModel m;m.author=L"Orosi\\test";m.description=L"Orosi <task> & \"model\" test";m.highest=true;m.hidden=true;
    TaskTrigger once;once.start=L"2027-01-02T03:04:05";once.end=L"2027-02-01T00:00:00";once.repeatInterval=L"PT1H";once.repeatDuration=L"P1D";once.stopAtDurationEnd=true;once.executionLimit=L"PT2H";once.delay=L"PT30M";
    TaskTrigger daily;daily.kind=TaskTrigger::Daily;daily.start=L"2027-01-02T08:00:00";daily.interval=2;daily.enabled=false;
    TaskTrigger weekly;weekly.kind=TaskTrigger::Weekly;weekly.start=L"2027-01-04T09:00:00";weekly.interval=3;weekly.days=(1u<<1)|(1u<<5);
    TaskTrigger monthly;monthly.kind=TaskTrigger::Monthly;monthly.start=L"2027-01-01T10:00:00";monthly.days=(1u<<0)|(1u<<14);monthly.lastDay=true;monthly.months=(1u<<0)|(1u<<6);
    TaskTrigger logon;logon.kind=TaskTrigger::Logon;logon.delay=L"PT5M";TaskTrigger boot;boot.kind=TaskTrigger::Boot;boot.delay=L"PT1M";TaskTrigger idle;idle.kind=TaskTrigger::Idle;
    m.triggers={once,daily,weekly,monthly,logon,boot,idle};m.actions={{L"C:\\Windows\\system32\\cmd.exe",L"/c exit 0",L"C:\\"},{L"notepad.exe",L"",L""}};
    m.onlyIfIdle=true;m.idleDuration=L"PT15M";m.idleWait=L"PT2H";m.restartOnIdle=true;m.disallowOnBatteries=false;m.stopOnBatteries=false;m.wakeToRun=true;m.onlyIfNetwork=true;
    m.startWhenAvailable=true;m.restartCount=3;m.restartInterval=L"PT5M";m.executionLimit=L"PT4H";m.deleteExpiredAfter=L"P30D";m.multipleInstances=L"Parallel";m.allowHardTerminate=false;return m;}
bool sameTrigger(const TaskTrigger& a,const TaskTrigger& b){return a.kind==b.kind&&a.enabled==b.enabled&&a.start==b.start&&a.end==b.end&&a.delay==b.delay&&a.repeatInterval==b.repeatInterval&&
    a.repeatDuration==b.repeatDuration&&a.stopAtDurationEnd==b.stopAtDurationEnd&&a.executionLimit==b.executionLimit&&((a.kind!=TaskTrigger::Daily&&a.kind!=TaskTrigger::Weekly)||a.interval==b.interval)&&
    a.days==b.days&&a.months==b.months&&a.lastDay==b.lastDay;}
Text sameTask(const TaskModel& a,const TaskModel& b,bool registered){
    if(a.triggers.size()!=b.triggers.size())return L"trigger count "+std::to_wstring(b.triggers.size());
    for(size_t i=0;i<a.triggers.size();++i)if(!sameTrigger(a.triggers[i],b.triggers[i]))return L"trigger "+std::to_wstring(i)+L" ("+b.triggers[i].source+L")";
    if(a.actions.size()!=b.actions.size())return L"action count";for(size_t i=0;i<a.actions.size();++i)if(a.actions[i].path!=b.actions[i].path||a.actions[i].args!=b.actions[i].args||a.actions[i].workdir!=b.actions[i].workdir)return L"action "+std::to_wstring(i);
    if(a.description!=b.description||(!registered&&a.author!=b.author))return L"registration info";if(a.highest!=b.highest||a.hidden!=b.hidden)return L"run level / hidden";
    if(a.onlyIfIdle!=b.onlyIfIdle||a.idleDuration!=b.idleDuration||a.idleWait!=b.idleWait||a.restartOnIdle!=b.restartOnIdle||a.stopOnIdleEnd!=b.stopOnIdleEnd)return L"idle conditions";
    if(a.disallowOnBatteries!=b.disallowOnBatteries||a.stopOnBatteries!=b.stopOnBatteries||a.wakeToRun!=b.wakeToRun||a.onlyIfNetwork!=b.onlyIfNetwork)return L"power / network conditions";
    if(a.startWhenAvailable!=b.startWhenAvailable)return L"StartWhenAvailable";if(a.restartCount!=b.restartCount||a.restartInterval!=b.restartInterval)return L"RestartOnFailure "+b.restartInterval+L" x"+std::to_wstring(b.restartCount);
    if(a.executionLimit!=b.executionLimit)return L"ExecutionTimeLimit "+b.executionLimit;if(a.deleteExpiredAfter!=b.deleteExpiredAfter)return L"DeleteExpiredTaskAfter "+b.deleteExpiredAfter;
    if(a.multipleInstances!=b.multipleInstances)return L"MultipleInstancesPolicy "+b.multipleInstances;if(a.allowHardTerminate!=b.allowHardTerminate)return L"AllowHardTerminate";
    if(a.allowDemandStart!=b.allowDemandStart)return L"AllowStartOnDemand";if(a.enabled!=b.enabled)return L"Enabled";
    return {};}
void taskModel(){
    TaskModel m=sampleTask();Text xml=taskToXml(m);
    step(L"xml round trip",[&]{auto back=taskFromXml(xml);Text d=sameTask(m,back,false);check(d.empty(),L"definition -> XML -> definition: "+(d.empty()?Text(L"identical"):d));});
    CoInitializeEx(nullptr,COINIT_MULTITHREADED);Target t;Text path=L"\\Orosi model test";
    step(L"register",[&]{try{deleteTask(t,path);}catch(const Failure&){}registerTask(t,path,xml,false);check(true,L"RegisterTask accepted the dialog XML");});
    step(L"read back",[&]{auto back=taskFromXml(taskDefinition(t,path));Text d=sameTask(m,back,true);check(d.empty(),L"scheduler definition == dialog definition: "+(d.empty()?Text(L"identical"):d));});
    step(L"update",[&]{m.description=L"updated";m.triggers.pop_back();registerTask(t,path,taskToXml(m),true);auto back=taskFromXml(taskDefinition(t,path));
        check(back.description==L"updated"&&back.triggers.size()==m.triggers.size(),L"Properties OK replaces the definition (description, 6 triggers)");});
    step(L"delete",[&]{deleteTask(t,path);bool gone=false;try{taskDefinition(t,path);}catch(const Failure&){gone=true;}check(gone,L"task deleted");});
}
// devmgr: the eight Device Manager views against CfgMgr32, and the driver round trip of the Driver tab
// (Update Driver with the installed package, Roll Back Driver) on a disposable guest.
void devmgrViews(){
    std::set<Text> present;{HDEVINFO h=SetupDiGetClassDevsW(nullptr,nullptr,nullptr,DIGCF_ALLCLASSES|DIGCF_PRESENT);SP_DEVINFO_DATA d{sizeof(d)};
        for(DWORD i=0;SetupDiEnumDeviceInfo(h,i,&d);++i){ULONG st=0,pr=0;wchar_t id[MAX_DEVICE_ID_LEN]{};CM_Get_DevNode_Status(&st,&pr,d.DevInst,0);
            if(!(st&DN_NO_SHOW_IN_DM)&&CM_Get_Device_IDW(d.DevInst,id,MAX_DEVICE_ID_LEN,0)==CR_SUCCESS)present.insert(id);}SetupDiDestroyDeviceInfoList(h);}
    const wchar_t* names[]={L"Devices by type",L"Devices by connection",L"Devices by container",L"Devices by driver",L"Drivers by type",L"Drivers by device",L"Resources by type",L"Resources by connection"};
    for(int v=0;v<8;++v)step(names[v],[&]{auto items=devmgr::build(devmgr::View(v),false);std::map<Text,int> seen;size_t groups=0,resources=0;bool parents=true;
        for(size_t i=0;i<items.size();++i){auto& it=items[i];if(i&&(it.parent<0||size_t(it.parent)>=i))parents=false;if((it.kind==2||(it.kind==0&&v==1))&&!it.instance.empty())++seen[it.instance];if(it.kind==1||it.kind==3)++groups;if(it.kind==4)++resources;}
        check(!items.empty()&&items[0].kind==0&&parents,Text(names[v])+L": computer root, "+std::to_wstring(items.size())+L" items, parents precede children");
        if(v==0||v==2||v==3||v==4||v==5){size_t missing=0,twice=0;for(auto& id:present){auto it=seen.find(id);if(it==seen.end())++missing;else if(it->second>1)++twice;}
            check(!missing&&!twice,Text(names[v])+L": each of "+std::to_wstring(present.size())+L" present devices once (missing "+std::to_wstring(missing)+L", repeated "+std::to_wstring(twice)+L")");}
        if(v==1){size_t missing=0;Text which;for(auto& id:present)if(!seen.count(id)){++missing;which+=L" "+id;}check(!missing,L"Devices by connection: every present device in the devnode tree (missing "+std::to_wstring(missing)+L")"+which);}
        if(v>=6)check(groups>=4&&resources>0,Text(names[v])+L": 4 resource types, "+std::to_wstring(resources)+L" ranges");});
    step(L"show hidden devices",[&]{auto all=devmgr::build(devmgr::View::ByType,true),shown=devmgr::build(devmgr::View::ByType,false);size_t ghosts=0;for(auto& i:all)ghosts+=i.hidden;
        check(all.size()>=shown.size(),L"hidden view "+std::to_wstring(all.size())+L" items >= "+std::to_wstring(shown.size())+L", "+std::to_wstring(ghosts)+L" not present");});
}
void devmgrDriver(Text instance){
    if(instance==L"auto")instance=pickDevice();check(!instance.empty(),L"driver test device: "+instance);if(instance.empty())return;
    auto before=deviceInfo(instance);
    step(L"driver files",[&]{auto files=devmgr::driverFiles(instance);check(before.service.empty()||!files.empty(),L"Driver Details lists "+std::to_wstring(files.size())+L" files ("+(files.empty()?Text{}:files[0].path)+L")");});
    step(L"available drivers",[&]{auto list=devmgr::availableDrivers(instance,L"",false,true);bool current=false;
        for(auto& c:list)current|=c.inf.find(before.infPath)!=Text::npos&&!before.infPath.empty();
        check(!list.empty()&&current,L"compatible drivers in the INF folder: "+std::to_wstring(list.size())+L", the installed "+before.infPath+L" among them");});
    step(L"search automatically",[&]{auto r=devmgr::updateDriver(instance,L"",false,nullptr);check(r==devmgr::Update::AlreadyBest||r==devmgr::Update::Installed,
        Text(L"Search automatically: ")+(r==devmgr::Update::AlreadyBest?L"best driver already installed":r==devmgr::Update::Installed?L"installed":L"none found"));});
    step(L"update and roll back",[&]{auto list=devmgr::availableDrivers(instance,L"",false,true);const devmgr::DriverChoice* same=nullptr;
        for(auto& c:list)if(c.inf.find(before.infPath)!=Text::npos)same=&c;check(same!=nullptr,L"installed package offered in the pick list");if(!same)return;
        auto pick=*same;auto r=devmgr::updateDriver(instance,pick.inf.substr(0,pick.inf.find_last_of(L"\\/")),false,&pick);
        check(r==devmgr::Update::Installed&&devmgr::canRollBack(instance),L"Update Driver (pick from list) installs and records the previous driver for Roll Back");
        wprintf(L"# roll back: start\n");fflush(stdout);devmgr::rollBack(instance);wprintf(L"# roll back: done\n");fflush(stdout);auto after=deviceInfo(instance);
        check(!devmgr::canRollBack(instance)&&after.infPath==before.infPath&&after.driverVersion==before.driverVersion&&!after.problem,L"Roll Back Driver: "+after.infPath+L" "+after.driverVersion+L", device working");});
}
// fsmgmt: Shared Folders on this computer. A share of a scratch folder is created with the wizard's
// "Administrators full, others read" preset, read back (path, description, descriptor, user limit, offline
// settings, which survive the other changes), its permissions replaced, then removed. Sessions and open
// files list (empty on a computer without a file server) and closing an unknown one fails as on Windows.
// aclui-apply: the system access control editor (aclui.dll CreateSecurityPage) writes what its page shows.
// A scratch folder gets an explicit Guests entry; on its Security page Users gets Write through the page's
// own check box notification, Guests is removed with the Remove button, the sheet applies, and the folder's
// ACL is read back: Users holds Write, Guests is gone, the inherited entries are unchanged.
namespace aclt{
const GUID iidSecurityInformation={0x965FC360,0x16FF,0x11d0,{0x91,0xCB,0x00,0xAA,0x00,0xBB,0xB7,0x23}};
struct CheckChange{NMHDR h;DWORD oldState,newState,checkBox;BOOL checked;ACCESS_MASK mask;}; // aclui's check list notification
constexpr UINT checkChanging=101;constexpr DWORD allowState=2,allowBox=1;constexpr int principalsId=1001,addId=1002,removeId=1003,checkListId=1004,editId=1011;
constexpr ACCESS_MASK writeMask=0x100116;
GENERIC_MAPPING fileMap{FILE_GENERIC_READ,FILE_GENERIC_WRITE,FILE_GENERIC_EXECUTE,FILE_ALL_ACCESS};
struct Folder final:ISecurityInformation{
    LONG refs=1;Text path;bool advanced;Folder(Text p,bool adv):path(std::move(p)),advanced(adv){}
    STDMETHODIMP QueryInterface(REFIID iid,void** out)override{
        if(IsEqualIID(iid,IID_IUnknown)||IsEqualIID(iid,iidSecurityInformation)){*out=static_cast<ISecurityInformation*>(this);AddRef();return S_OK;}*out=nullptr;return E_NOINTERFACE;}
    STDMETHODIMP_(ULONG) AddRef()override{return ULONG(InterlockedIncrement(&refs));}
    STDMETHODIMP_(ULONG) Release()override{LONG n=InterlockedDecrement(&refs);if(!n)delete this;return ULONG(n);}
    STDMETHODIMP GetObjectInformation(PSI_OBJECT_INFO info)override{*info={};info->dwFlags=SI_EDIT_PERMS|SI_CONTAINER|(advanced?SI_ADVANCED:0);info->hInstance=GetModuleHandleW(nullptr);info->pszObjectName=path.data();return S_OK;}
    STDMETHODIMP GetSecurity(SECURITY_INFORMATION what,PSECURITY_DESCRIPTOR* out,BOOL)override{return HRESULT_FROM_WIN32(GetNamedSecurityInfoW(path.data(),SE_FILE_OBJECT,what,nullptr,nullptr,nullptr,nullptr,out));}
    STDMETHODIMP SetSecurity(SECURITY_INFORMATION what,PSECURITY_DESCRIPTOR sd)override{
        PACL dacl=nullptr;BOOL present=FALSE,def=FALSE;SECURITY_DESCRIPTOR_CONTROL control=0;DWORD rev=0;GetSecurityDescriptorControl(sd,&control,&rev);GetSecurityDescriptorDacl(sd,&present,&dacl,&def);
        what|=(control&SE_DACL_PROTECTED)?PROTECTED_DACL_SECURITY_INFORMATION:UNPROTECTED_DACL_SECURITY_INFORMATION;
        return HRESULT_FROM_WIN32(SetNamedSecurityInfoW(path.data(),SE_FILE_OBJECT,what,nullptr,nullptr,dacl,nullptr));}
    STDMETHODIMP GetAccessRights(GUID*,DWORD,PSI_ACCESS* access,ULONG* count,ULONG* def)override{
        static SI_ACCESS rights[]={{&GUID_NULL,FILE_ALL_ACCESS,L"Full control",SI_ACCESS_GENERAL},{&GUID_NULL,0x1301BF,L"Modify",SI_ACCESS_GENERAL},
            {&GUID_NULL,0x1200A9,L"Read & execute",SI_ACCESS_GENERAL},{&GUID_NULL,0x120089,L"Read",SI_ACCESS_GENERAL},{&GUID_NULL,writeMask,L"Write",SI_ACCESS_GENERAL}};
        *access=rights;*count=ULONG(std::size(rights));*def=2;return S_OK;}
    STDMETHODIMP MapGeneric(GUID*,UCHAR*,ACCESS_MASK* mask)override{MapGenericMask(mask,&fileMap);return S_OK;}
    STDMETHODIMP GetInheritTypes(PSI_INHERIT_TYPE* types,ULONG* count)override{*types=nullptr;*count=0;return S_OK;}
    STDMETHODIMP PropertySheetPageCallback(HWND,UINT,SI_PAGE_TYPE)override{return S_OK;}};
void pump(DWORD ms){DWORD end=GetTickCount()+ms;MSG m;while(GetTickCount()<end){while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}Sleep(20);}}
Text accountName(const wchar_t* sddlSid){PSID sid=nullptr;ConvertStringSidToSidW(sddlSid,&sid);wchar_t n[256]{},d[256]{};DWORD nn=256,dn=256;SID_NAME_USE use;
    if(sid)LookupAccountSidW(nullptr,sid,n,&nn,d,&dn,&use);if(sid)LocalFree(sid);return n;}
int findPrincipal(HWND list,const Text& name){int n=ListView_GetItemCount(list);for(int i=0;i<n;++i){wchar_t t[256]{};ListView_GetItemText(list,i,0,t,256);if(!_wcsnicmp(t,name.c_str(),name.size()))return i;}return -1;}
void select(HWND list,int i){ListView_SetItemState(list,-1,0,LVIS_SELECTED|LVIS_FOCUSED);ListView_SetItemState(list,i,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);pump(200);}
struct Entries{ACCESS_MASK users=0;bool guests=false;int inherited=0;};
Entries read(const Text& path){Entries e;PACL dacl=nullptr;PSECURITY_DESCRIPTOR sd=nullptr;Text p=path;
    if(GetNamedSecurityInfoW(p.data(),SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,nullptr,nullptr,&dacl,nullptr,&sd)!=ERROR_SUCCESS)return e;
    PSID users=nullptr,guests=nullptr;ConvertStringSidToSidW(L"BU",&users);ConvertStringSidToSidW(L"BG",&guests);
    for(DWORD i=0;dacl&&i<dacl->AceCount;++i){ACCESS_ALLOWED_ACE* a=nullptr;if(!GetAce(dacl,i,reinterpret_cast<void**>(&a)))continue;
        if(a->Header.AceFlags&INHERITED_ACE){++e.inherited;continue;}
        if(a->Header.AceType!=ACCESS_ALLOWED_ACE_TYPE)continue;PSID s=&a->SidStart;
        if(EqualSid(s,users)){ACCESS_MASK m=a->Mask;MapGenericMask(&m,&fileMap);e.users|=m;}if(EqualSid(s,guests))e.guests=true;}
    LocalFree(users);LocalFree(guests);LocalFree(sd);return e;}
}
void acluiApply(){
    const Text folder=L"C:\\OrosiAclTest";CreateDirectoryW(folder.c_str(),nullptr);
    step(L"aclui apply",[&]{
        { // an explicit Guests entry to remove
            PACL old=nullptr,dacl=nullptr;PSECURITY_DESCRIPTOR sd=nullptr;Text p=folder;
            if(DWORD rc=GetNamedSecurityInfoW(p.data(),SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,nullptr,nullptr,&old,nullptr,&sd))throw Failure{L"Read the folder ACL",rc,false};
            EXPLICIT_ACCESS_W ea{};ea.grfAccessPermissions=FILE_GENERIC_READ;ea.grfAccessMode=GRANT_ACCESS;ea.grfInheritance=SUB_CONTAINERS_AND_OBJECTS_INHERIT;
            ea.Trustee.TrusteeForm=TRUSTEE_IS_SID;PSID guests=nullptr;ConvertStringSidToSidW(L"BG",&guests);ea.Trustee.ptstrName=static_cast<LPWSTR>(guests);
            DWORD rc=SetEntriesInAclW(1,&ea,old,&dacl);if(!rc)rc=SetNamedSecurityInfoW(p.data(),SE_FILE_OBJECT,DACL_SECURITY_INFORMATION|UNPROTECTED_DACL_SECURITY_INFORMATION,nullptr,nullptr,dacl,nullptr);
            LocalFree(guests);LocalFree(dacl);LocalFree(sd);if(rc)throw Failure{L"Give Guests an entry",rc,false};}
        auto before=aclt::read(folder);check(before.guests&&(before.users&aclt::writeMask)!=aclt::writeMask,L"Scratch folder: Guests entry, Users without Write, "+std::to_wstring(before.inherited)+L" inherited");
        using Create=HPROPSHEETPAGE(WINAPI*)(LPSECURITYINFO);HMODULE m=LoadLibraryW(L"aclui.dll");
        auto create=m?reinterpret_cast<Create>(reinterpret_cast<void*>(GetProcAddress(m,"CreateSecurityPage"))):nullptr;if(!create)throw Failure{L"Load aclui",GetLastError(),false};
        auto info=new aclt::Folder(folder,false);HPROPSHEETPAGE page=create(info);info->Release(); // the page keeps its own reference
        if(!page)throw Failure{L"CreateSecurityPage",GetLastError(),false};
        PROPSHEETHEADERW ph{sizeof(ph)};ph.dwFlags=PSH_MODELESS;ph.pszCaption=L"OrosiAclTest";ph.nPages=1;ph.phpage=&page;
        HWND sheet=reinterpret_cast<HWND>(PropertySheetW(&ph));if(!sheet)throw Failure{L"Open the security page",GetLastError(),false};
        aclt::pump(2500);HWND pg=PropSheet_GetCurrentPageHwnd(sheet),list=GetDlgItem(pg,aclt::principalsId),boxes=GetDlgItem(pg,aclt::checkListId);
        int shown=ListView_GetItemCount(list);check(shown>=2,L"Security page lists "+std::to_wstring(shown)+L" principals");
        Text users=aclt::accountName(L"BU"),guests=aclt::accountName(L"BG");int u=aclt::findPrincipal(list,users);check(u>=0,L"Users listed ("+users+L")");
        if(u>=0){aclt::select(list,u);aclt::CheckChange c{};c.h.hwndFrom=boxes;c.h.idFrom=aclt::checkListId;c.h.code=aclt::checkChanging;c.newState=aclt::allowState;c.checkBox=aclt::allowBox;c.checked=TRUE;c.mask=aclt::writeMask;
            SendMessageW(pg,WM_NOTIFY,aclt::checkListId,reinterpret_cast<LPARAM>(&c));aclt::pump(300);}
        int g=aclt::findPrincipal(list,guests);check(g>=0,L"Guests listed ("+guests+L")");
        if(g>=0){aclt::select(list,g);SendMessageW(pg,WM_COMMAND,MAKEWPARAM(aclt::removeId,BN_CLICKED),reinterpret_cast<LPARAM>(GetDlgItem(pg,aclt::removeId)));aclt::pump(300);
            check(aclt::findPrincipal(list,guests)<0,L"Remove takes Guests off the page");}
        BOOL applied=BOOL(SendMessageW(sheet,PSM_APPLY,0,0));aclt::pump(500);DestroyWindow(sheet);aclt::pump(200);
        auto after=aclt::read(folder);
        check(applied&&(after.users&aclt::writeMask)==aclt::writeMask,L"Apply: Users holds Write on the folder");
        check(!after.guests,L"Apply: the Guests entry is gone");
        check(after.inherited==before.inherited,L"Apply: inherited entries unchanged ("+std::to_wstring(after.inherited)+L")");
        { // a page with Advanced (files, folders) shows the permissions and changes them through Edit...
            auto view=new aclt::Folder(folder,true);HPROPSHEETPAGE vp=create(view);view->Release();
            PROPSHEETHEADERW vh{sizeof(vh)};vh.dwFlags=PSH_MODELESS;vh.pszCaption=L"OrosiAclTest";vh.nPages=1;vh.phpage=&vp;
            HWND vs=vp?reinterpret_cast<HWND>(PropertySheetW(&vh)):nullptr;aclt::pump(1500);HWND vpg=vs?PropSheet_GetCurrentPageHwnd(vs):nullptr;
            HWND edit=vpg?GetDlgItem(vpg,aclt::editId):nullptr,add=vpg?GetDlgItem(vpg,aclt::addId):nullptr;
            check(edit&&IsWindowVisible(edit)&&add&&!IsWindowVisible(add)&&!IsWindowEnabled(GetDlgItem(vpg,aclt::checkListId)),L"Page with Advanced: read-only permissions, Edit... instead of Add/Remove");
            if(vs)DestroyWindow(vs);aclt::pump(200);}});
    RemoveDirectoryW(folder.c_str());}
void fsmgmtShares(){
    const Text name=L"OrosiFsTest",folder=L"C:\\OrosiFsTest";CreateDirectoryW(folder.c_str(),nullptr);
    Target local;try{stopSharing(local,name);}catch(const Failure&){} // a leftover from an aborted run
    auto aceSummary=[](const std::vector<BYTE>& sd){Text out;BOOL present=FALSE,def=FALSE;PACL dacl=nullptr;if(sd.empty()||!GetSecurityDescriptorDacl(const_cast<BYTE*>(sd.data()),&present,&dacl,&def)||!dacl)return out;
        for(DWORD i=0;i<dacl->AceCount;++i){ACCESS_ALLOWED_ACE* a=nullptr;if(!GetAce(dacl,i,reinterpret_cast<void**>(&a)))continue;LPWSTR s=nullptr;ConvertSidToStringSidW(&a->SidStart,&s);
            wchar_t e[96];swprintf(e,96,L"%ls%ls:%lX",i?L" ":L"",s?s:L"?",a->Mask);out+=e;if(s)LocalFree(s);}return out;};
    step(L"create",[&]{fsmgmt::addShare(local,name,folder,L"Orosi test share",fsmgmt::presetDescriptor(fsmgmt::Preset::AdminFullOthersRead));
        auto s=fsmgmt::share(local,name);check(!_wcsicmp(s.path.c_str(),folder.c_str())&&s.remark==L"Orosi test share"&&s.maxUses==DWORD(-1),L"New share: path, description, no user limit ("+s.path+L")");
        auto acl=aceSummary(fsmgmt::shareDescriptor(local,name));check(acl==L"S-1-5-32-544:1F01FF S-1-1-0:1200A9",L"Preset Administrators full, others read: "+acl);
        bool listed=false;for(auto& x:fsmgmt::shares(local))listed|=x.name==name&&!x.special;check(listed,L"The share is listed with its folder path");});
    step(L"folder security",[&]{ // what the Security tab reads: the folder's owner and access control list
        PSID owner=nullptr;PACL dacl=nullptr;PSECURITY_DESCRIPTOR sd=nullptr;Text path=folder;
        DWORD rc=GetNamedSecurityInfoW(path.data(),SE_FILE_OBJECT,OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION,&owner,nullptr,&dacl,nullptr,&sd);
        LPWSTR o=nullptr;if(owner)ConvertSidToStringSidW(owner,&o);
        check(rc==ERROR_SUCCESS&&owner&&dacl&&dacl->AceCount>0,L"Folder security: rc "+std::to_wstring(rc)+L", owner "+(o?Text(o):Text(L"none"))+L", "+std::to_wstring(dacl?dacl->AceCount:0)+L" entries");
        if(o)LocalFree(o);if(sd)LocalFree(sd);});
    step(L"general",[&]{fsmgmt::setShareGeneral(local,name,L"Changed",5);auto s=fsmgmt::share(local,name);check(s.remark==L"Changed"&&s.maxUses==5,L"General: description and user limit 5 written");
        fsmgmt::setShareGeneral(local,name,L"Changed",DWORD(-1));check(fsmgmt::share(local,name).maxUses==DWORD(-1),L"General: Maximum allowed restored");});
    step(L"offline",[&]{check(fsmgmt::offline(local,name)==fsmgmt::Offline::Manual,L"Offline settings default: only the files users specify");
        fsmgmt::setOffline(local,name,fsmgmt::Offline::None);check(fsmgmt::offline(local,name)==fsmgmt::Offline::None,L"Offline settings: no files available offline");
        fsmgmt::setOffline(local,name,fsmgmt::Offline::AutomaticOptimized);fsmgmt::setShareGeneral(local,name,L"Again",DWORD(-1));
        check(fsmgmt::offline(local,name)==fsmgmt::Offline::AutomaticOptimized,L"Offline settings: automatic, optimized, kept across a description change");});
    step(L"permissions",[&]{fsmgmt::setShareDescriptor(local,name,fsmgmt::presetDescriptor(fsmgmt::Preset::AllRead));auto acl=aceSummary(fsmgmt::shareDescriptor(local,name));
        check(acl==L"S-1-1-0:1200A9",L"Share Permissions replaced: Everyone Read ("+acl+L")");});
    step(L"sessions",[&]{auto s=fsmgmt::sessions(local);check(true,L"Sessions listed: "+std::to_wstring(s.size()));
        try{fsmgmt::closeSession(local,L"\\\\NO-SUCH-CLIENT",L"");check(false,L"Closing an unknown session fails");}catch(const Failure& f){check(f.code==NERR_ClientNameNotFound,L"Closing an unknown session: NERR_ClientNameNotFound ("+std::to_wstring(f.code)+L")");}});
    step(L"open files",[&]{auto f=fsmgmt::openFiles(local);check(true,L"Open files listed: "+std::to_wstring(f.size()));
        try{fsmgmt::closeFile(local,0x7FFF1234);check(false,L"Closing an unknown open file fails");}catch(const Failure& e){check(e.code==NERR_FileIdNotFound,L"Closing an unknown open file: NERR_FileIdNotFound ("+std::to_wstring(e.code)+L")");}});
    step(L"stop sharing",[&]{stopSharing(local,name);bool listed=false;for(auto& x:fsmgmt::shares(local))listed|=x.name==name;check(!listed,L"Stop Sharing removes the share");});
    RemoveDirectoryW(folder.c_str());}
// A crash inside a system component ends the run without a "not ok" line: name it first.
LONG CALLBACK crashTrace(EXCEPTION_POINTERS* e){
    DWORD c=e->ExceptionRecord->ExceptionCode;
    if(c<0xC0000000u)return EXCEPTION_CONTINUE_SEARCH; // C++ throws, debug prints, thread names
    HMODULE m{};wchar_t name[MAX_PATH]{};
    if(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,static_cast<LPCWSTR>(e->ExceptionRecord->ExceptionAddress),&m))GetModuleFileNameW(m,name,MAX_PATH);
    wprintf(L"# exception 0x%08lX at %ls+0x%llX\n",c,name,static_cast<unsigned long long>(static_cast<const char*>(e->ExceptionRecord->ExceptionAddress)-reinterpret_cast<const char*>(m)));
    void* frames[24]{};USHORT n=RtlCaptureStackBackTrace(0,24,frames,nullptr);
    for(USHORT i=0;i<n;++i){HMODULE f{};wchar_t fn[MAX_PATH]{};
        if(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,static_cast<LPCWSTR>(frames[i]),&f))GetModuleFileNameW(f,fn,MAX_PATH);
        const wchar_t* base=wcsrchr(fn,L'\\');wprintf(L"#   %ls+0x%llX\n",base?base+1:fn,static_cast<unsigned long long>(static_cast<const char*>(frames[i])-reinterpret_cast<const char*>(f)));}
    fflush(stdout);
    return EXCEPTION_CONTINUE_SEARCH;}
int wmain(int argc,wchar_t** argv){
    AddVectoredExceptionHandler(1,crashTrace);
    if(argc<2){fwprintf(stderr,L"usage: mmc_renaissance_ops_tests cells | services <name> | device <instance|auto> | boot | msconfig-service <name>\n");return 2;}
    Text verb=argv[1],arg=argc>2?argv[2]:L"";
    if(verb==L"task-model")taskModel();else if(verb==L"task-history-on"){step(L"enable all tasks history",[&]{setTaskHistoryEnabled(Target{},true);check(taskHistoryEnabled(Target{}),L"Microsoft-Windows-TaskScheduler/Operational enabled");});}
    else if(verb==L"task-history-probe"){step(L"history probe",[&]{static const GUID g={0xde7b24ea,0x73c8,0x4a09,{0x98,0x5d,0x5b,0xda,0xdc,0xfa,0x90,0x17}};REGHANDLE reg=0;
        check(EventRegister(&g,nullptr,nullptr,&reg)==ERROR_SUCCESS,L"EventRegister Microsoft-Windows-TaskScheduler");EVENT_DESCRIPTOR d;EventDescCreate(&d,106,0,16,4,106,0,0x8000000000000000ULL);
        for(int i=0;i<50&&!EventProviderEnabled(reg,4,0x8000000000000000ULL);++i)Sleep(100);
        const wchar_t* name=L"\\history probe";const wchar_t* user=L"probe";EVENT_DATA_DESCRIPTOR data[2];EventDataDescCreate(&data[0],name,DWORD((wcslen(name)+1)*2));EventDataDescCreate(&data[1],user,DWORD((wcslen(user)+1)*2));
        check(EventWrite(reg,&d,2,data)==ERROR_SUCCESS,L"EventWrite 106");EventUnregister(reg);Sleep(3000);auto rows=taskHistory(Target{},L"\\history probe");
        check(!rows.empty()&&rows[0].id==L"106",L"probe event read back by the History reader ("+std::to_wstring(rows.size())+L")");});}
    else if(verb==L"task-history"){step(L"history "+arg,[&]{auto rows=taskHistory(Target{},arg);for(auto& r:rows)wprintf(L"row %ls | %ls | %ls | %ls | %ls | %ls | %ls\n",r.level.c_str(),r.time.c_str(),r.id.c_str(),r.category.c_str(),r.opcode.c_str(),r.correlation.c_str(),r.general.c_str());
        bool started=false,triggered=false,registered=false;for(auto& r:rows){started|=r.id==L"100";triggered|=r.id==L"110";registered|=r.id==L"106"||r.id==L"140";}
        check(registered&&triggered&&started,L"History of "+arg+L": registered, triggered by user, started ("+std::to_wstring(rows.size())+L" events)");
        bool quoted=false,opcodes=false,correlated=false;for(auto& r:rows){quoted|=r.id==L"100"&&r.general.find(L"\""+arg+L"\"")!=Text::npos;opcodes|=r.id==L"100"&&r.opcode==L"Start";correlated|=r.id==L"100"&&r.correlation.size()==38;}
        check(quoted,L"event 100 text names the task in quotes");check(opcodes,L"event 100 opcode Start");check(correlated,L"event 100 correlation is the instance id");});}
    else if(verb==L"task-run"){CoInitializeEx(nullptr,COINIT_MULTITHREADED);step(L"task-run "+arg,[&]{controlTask(Target{},arg,true);Sleep(3000);
        bool found=false;for(auto& r:runningTasks(Target{}))found|=!_wcsicmp(r.path.c_str(),arg.c_str());check(found,L"running tasks list "+arg);});}else if(verb==L"task-sample"){CoInitializeEx(nullptr,COINIT_MULTITHREADED);step(L"task-sample "+arg,[&]{auto s=arg.rfind(L'\\');if(s&&s!=Text::npos)for(size_t k=arg.find(L'\\',1);k!=Text::npos&&k<=s;k=arg.find(L'\\',k+1)){try{createTaskFolder(Target{},arg.substr(0,k));}catch(const Failure&){}}registerTask(Target{},arg,taskToXml(sampleTask()),true);check(true,L"registered "+arg);});}else if(verb==L"task-xml"||verb==L"task-delete"){CoInitializeEx(nullptr,COINIT_MULTITHREADED);step(verb+L" "+arg,[&]{if(verb==L"task-xml"){auto x=taskDefinition(Target{},arg);for(size_t i=0;i<x.size();){size_t e=x.find(L'\n',i);wprintf(L"xml %ls\n",x.substr(i,e==Text::npos?Text::npos:e-i).c_str());if(e==Text::npos)break;i=e+1;}check(true,L"read "+arg);}else{deleteTask(Target{},arg);check(true,L"deleted "+arg);}});}else if(verb==L"cells")cells();else if(verb==L"services")services(arg.empty()?L"Spooler":arg);else if(verb==L"device")device(arg.empty()?L"auto":arg);
    else if(verb==L"boot")boot();else if(verb==L"msconfig-legacy")msconfigLegacy();else if(verb==L"msconfig-texts")msconfigTexts();else if(verb==L"delayed")delayed();else if(verb==L"manifest")manifests();else if(verb==L"apppaths")appPaths();else if(verb==L"device-hidden")deviceHidden();else if(verb==L"device-connection")deviceConnection();else if(verb==L"share-perms")sharePerms();else if(verb==L"cert-pfx")certPfx();else if(verb==L"wmi-setsd")wmiSetSd();else if(verb==L"service-security")serviceSecurity(arg.empty()?L"Spooler":arg);else if(verb==L"service-props")serviceProps(arg.empty()?L"RpcSs":arg);else if(verb==L"device-props")deviceProps(arg.empty()?L"auto":arg);else if(verb==L"reboot-apply")rebootApply();else if(verb==L"reboot-verify")rebootVerify();else if(verb==L"msconfig-service")msconfigService(arg.empty()?L"Spooler":arg);else if(verb==L"devmgr-views")devmgrViews();else if(verb==L"devmgr-driver")devmgrDriver(arg.empty()?L"auto":arg);else if(verb==L"fsmgmt")fsmgmtShares();else if(verb==L"aclui-apply")acluiApply();else{fwprintf(stderr,L"unknown verb\n");return 2;}
    wprintf(L"ops %ls: %d passed, %d failed\n",verb.c_str(),passed,failed);return failed;
}
