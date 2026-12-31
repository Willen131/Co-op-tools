// Purpose: observe actual private GPUI search IMM call returns without injecting input.
// Entry: enable, record_association, api and hidden_edge; only the explicit observe diagnostic.
// Scope: one retained popup HWND on its own UI thread on the private input desktop.
// Ownership: bounded integer status rows; no text, candidate strings or external handles.
// Thread: bounded append-only checkpoints; only a real hidden transition publishes the terminal row.
// Failure: missing/overflowed/incomplete receipts are not release or composition evidence.
use super::{private_stage, qpc_now, PreserveError};
use windows::core::w;
use std::{cell::{Cell,RefCell}, ffi::OsStr, fs::{File,OpenOptions}, io::Write, os::windows::fs::OpenOptionsExt,
    path::Path, sync::{Mutex,OnceLock}};
use windows::Win32::{
    Foundation::{HANDLE,HWND},
    Storage::FileSystem::FILE_FLAG_OPEN_REPARSE_POINT,
    System::{StationsAndDesktops::{GetProcessWindowStation,GetThreadDesktop,GetUserObjectInformationW,UOI_IO,UOI_NAME},
             Threading::{GetCurrentThreadId,GetCurrentProcessId}},
    UI::{Input::{Ime::{ImmGetContext,ImmReleaseContext,ImmGetOpenStatus,ImmGetConversionStatus,
                       HIMC,IME_CONVERSION_MODE},KeyboardAndMouse::{GetKeyboardLayout,GetFocus,GetActiveWindow}},
        WindowsAndMessaging::{GetForegroundWindow,GetWindowThreadProcessId,GetPropW,SetPropW,RemovePropW,IsWindow,IsWindowVisible}}
};
struct RouteLog { file:File, rows:u8 }
struct Config { file:Mutex<Option<File>>, tsf:Mutex<Option<File>>, route:Mutex<Option<RouteLog>>, raw:Mutex<Option<RouteLog>>, hz:i64, tid:u32, compose:bool }
static CONFIG: OnceLock<Config> = OnceLock::new();
const CAP:usize=240;
#[derive(Clone,Copy)]
struct Row(i64,&'static str,i64);
const EMPTY:Row=Row(0,"",0);
struct Buffer { target:usize, pending:Option<(usize,Row)>, rows:[Row;CAP], used:usize, written:usize,
    overflow:bool, detached:bool, checking_hidden:bool, finished:bool }
thread_local! {static BUF:RefCell<Buffer>=const{RefCell::new(Buffer{target:0,pending:None,
    rows:[EMPTY;CAP],used:0,written:0,overflow:false,detached:false,checking_hidden:false,finished:false})};}

// Equality token only. It never owns or logs the HIMC; each live acquisition is released immediately.
thread_local!{static BEFORE_FOCUS:Cell<usize>=const{Cell::new(0)};}
fn user_name(h:HANDLE)->Option<Vec<u16>>{
    let mut name=[0u16;64];let mut used=0;
    unsafe{GetUserObjectInformationW(h,UOI_NAME,Some(name.as_mut_ptr().cast()),std::mem::size_of_val(&name) as u32,
        Some(&mut used)).ok()?;}
    if used<2 || used as usize>name.len()*2 || used%2!=0 || name[(used/2-1)as usize]!=0 {return None;}
    Some(name[..(used/2-1)as usize].to_vec())
}
fn scope()->bool {
    unsafe{
        let Ok(d)=GetThreadDesktop(GetCurrentThreadId()) else{return false};
        let Ok(w)=GetProcessWindowStation() else{return false};
        let (Some(dn),Some(wn))=(user_name(HANDLE(d.0)),user_name(HANDLE(w.0)))else{return false};
        let mut io=0i32;let mut used=0;
        if GetUserObjectInformationW(HANDLE(d.0),UOI_IO,Some((&mut io as *mut i32).cast()),4,Some(&mut used)).is_err()
            || used!=4 || io==0{return false;}
        let Ok(name)=String::from_utf16(&dn) else{return false};
        let Ok(station)=String::from_utf16(&wn) else{return false};
        let Some(id)=name.strip_prefix("CoopSoak-{").and_then(|s|s.strip_suffix('}')) else{return false};
        station.eq_ignore_ascii_case("WinSta0") && id.len()==36 && id.bytes().enumerate().all(|(i,c)|
            if matches!(i,8|13|18|23){c==b'-'}else{c.is_ascii_hexdigit()})
    }
}
fn own(h:HWND)->bool{
    unsafe{let mut pid=0;IsWindow(Some(h)).as_bool() && GetWindowThreadProcessId(h,Some(&mut pid))==GetCurrentThreadId()
        && pid==GetCurrentProcessId()}
}
pub(super) fn enable(dir:&Path,hz:i64){
    if CONFIG.get().is_some() || hz<=0 || dir.parent().and_then(Path::file_name)!=Some(OsStr::new("clay-light"))
        || !std::env::args_os().any(|a|a=="--warm-standby") || !std::env::args_os().any(|a|a=="--start-hidden")
        || !private_stage(dir) || !scope() {return;}
    // Create exclusively before the experiment; never follow or replace prior evidence.
    if let Ok(file)=OpenOptions::new().write(true).create_new(true).custom_flags(FILE_FLAG_OPEN_REPARSE_POINT.0)
        .open(dir.join("ime-search-observe.qpc")){
        let compose=std::env::var_os("COOP_WU02_IME_COMPOSE").as_deref()==Some(OsStr::new("1"));
        let tsf=compose.then(|| OpenOptions::new().write(true).create_new(true)
            .custom_flags(FILE_FLAG_OPEN_REPARSE_POINT.0).open(dir.join("ime-tsf-focus.qpc")).ok()).flatten();
        let route=compose.then(|| OpenOptions::new().write(true).create_new(true)
            .custom_flags(FILE_FLAG_OPEN_REPARSE_POINT.0).open(dir.join("ime-key-route.qpc")).ok())
            .flatten().and_then(|mut file|{
                writeln!(file,"v1 {hz}").ok()?;
                Some(RouteLog{file,rows:0})
            });
        let raw=compose.then(||OpenOptions::new().write(true).create_new(true)
            .custom_flags(FILE_FLAG_OPEN_REPARSE_POINT.0).open(dir.join("ime-raw-window.qpc")).ok()).flatten()
            .and_then(|mut file|{writeln!(file,"v1 {hz}").ok()?;Some(RouteLog{file,rows:0})});
        let _=CONFIG.set(Config{file:Mutex::new(Some(file)),tsf:Mutex::new(tsf),route:Mutex::new(route),raw:Mutex::new(raw),hz,
            tid:unsafe{GetCurrentThreadId()},compose});
    }
}
impl Buffer {fn push(&mut self,r:Row){
    if self.used<CAP{self.rows[self.used]=r;self.used+=1;}else{self.overflow=true;}
}}
// Write only the unsaved suffix. On partial I/O the caller closes the handle and never retries.
#[cfg(test)]
fn append_pending(b:&mut Buffer, f:&mut impl Write, hz:i64,pid:u32,tid:u32)->std::io::Result<()> {
    append_protocol(b,f,hz,pid,tid,"v1")
}
fn append_protocol(b:&mut Buffer, f:&mut impl Write, hz:i64,pid:u32,tid:u32,version:&str)->std::io::Result<()> {
    if b.overflow || b.written==b.used {return Ok(());}
    let mut bytes=Vec::new();
    if b.written==0 {writeln!(bytes,"{version} {hz} {pid} {tid} {}",b.target)?;}
    for Row(t,name,v) in &b.rows[b.written..b.used]{writeln!(bytes,"e {t} {name} {v}")?;}
    f.write_all(&bytes)?;
    f.flush()?;
    b.written=b.used;
    Ok(())
}
fn publish(b:&mut Buffer){
    let Some(cfg)=CONFIG.get()else{return;};
    if b.target==0 || cfg.tid!=unsafe{GetCurrentThreadId()} {return;}
    let Ok(mut slot)=cfg.file.try_lock()else{return;};
    if let Some(f)=slot.as_mut() {
        if append_protocol(b,f,cfg.hz,unsafe{GetCurrentProcessId()},cfg.tid,"v2").is_err() {slot.take();}
    }
}
fn push(label:&'static str,v:i64){
    let tick=qpc_now();
    BUF.with(|cell|if let Ok(mut state)=cell.try_borrow_mut(){
        let b=&mut *state;if !b.finished{b.push(Row(tick,label,v));publish(b);}
    });
}
fn matches(h:HWND)->bool{BUF.with(|b|b.try_borrow().is_ok_and(|s|!s.finished&&s.target!=0&&s.target==h.0 as usize))}
pub(super) fn record_association(h:HWND){
    if !CONFIG.get().is_some_and(|c|c.tid==unsafe{GetCurrentThreadId()}){return;}
    let _error=PreserveError::new();
    if !own(h)||!scope(){return;}
    let id=h.0 as usize;let now=qpc_now();
    BUF.with(|cell|{let Ok(mut state)=cell.try_borrow_mut() else{return};let b=&mut *state;
        if b.target!=0 || b.finished{return;}
        b.target=id;
        if let Some((n,row))=b.pending.take(){if n==id{b.push(row);}}
        b.push(Row(now,"bound",1));publish(b);});
}
struct Associated {h:HWND,ctx:HIMC,release:&'static str}
impl Drop for Associated{fn drop(&mut self){push(self.release,unsafe{ImmReleaseContext(self.h,self.ctx).as_bool()} as i64);}}
// Publish only monotonically advancing booleans for this exact, retained search window.
fn phase(h:HWND,next:usize) {
    if !CONFIG.get().is_some_and(|c|c.compose){return;}
    let key=w!("CoopTools.WU02.C19.ImeState");
    unsafe{
        if next==0 {let _=RemovePropW(h,key);return;}
        if !IsWindowVisible(h).as_bool() || GetFocus()!=h || GetForegroundWindow()!=h || GetActiveWindow()!=h
            || (GetKeyboardLayout(0).0 as usize & 0xffff)!=0x0804 || GetPropW(h,key).0 as usize!=next-1 {return;}
        let _=SetPropW(h,key,Some(HANDLE(next as *mut std::ffi::c_void)));
    }
}
// Do not even classify messages outside the armed, bound private compose window.
pub(super) fn route_bound(h:HWND)->bool{
    CONFIG.get().is_some_and(|cfg|cfg.compose && cfg.tid==unsafe{GetCurrentThreadId()}) && matches(h)
}
// This is independent of the authorization journal. Only the real bound
// compose window in phase 1..3 can produce bounded route category/status rows.
pub(super) fn record_key_route(h:HWND,label:&'static str,consumed:bool){
    if !matches!(label,"processkey"|"packet"|"ordinary-down"|"char"){return;}
    let Some(cfg)=CONFIG.get()else{return;};
    if !cfg.compose || cfg.tid!=unsafe{GetCurrentThreadId()} || !matches(h){return;}
    let _error=PreserveError::new();
    if !own(h)||!scope()||!unsafe{
        IsWindowVisible(h).as_bool() && GetFocus()==h && GetForegroundWindow()==h && GetActiveWindow()==h
            && (GetKeyboardLayout(0).0 as usize & 0xffff)==0x0804
            && matches!(GetPropW(h,w!("CoopTools.WU02.C19.ImeState")).0 as usize,1..=3)
    }{return;}
    if let Ok(mut slot)=cfg.route.try_lock(){
        if let Some(route)=slot.as_mut(){
            let tick=qpc_now();
            if route.rows>=32 || tick<=0 || writeln!(route.file,"r {} {} {}",tick,label,consumed as u8).is_err(){
                slot.take();
            }else{route.rows+=1;}
        }
    }
}
fn scoped_route(h:HWND)->bool{
    route_bound(h) && own(h) && scope() && unsafe{
        IsWindowVisible(h).as_bool() && GetFocus()==h && GetForegroundWindow()==h && GetActiveWindow()==h
            && (GetKeyboardLayout(0).0 as usize & 0xffff)==0x0804
            && matches!(GetPropW(h,w!("CoopTools.WU02.C19.ImeState")).0 as usize,1..=3)
    }
}
fn raw_row(h:HWND,label:&'static str,bits:u8){
    let _error=PreserveError::new();
    if !scoped_route(h){return;}
    let Some(cfg)=CONFIG.get()else{return;};
    if let Ok(mut lock)=cfg.raw.try_lock(){if let Some(log)=lock.as_mut(){
        let q=qpc_now();
        if log.rows>=48 || q<=0 || writeln!(log.file,"e {q} {label} {bits}").is_err(){lock.take();}
        else{log.rows+=1;}
    }}
}
pub(super) fn raw(h:HWND,label:&'static str,comp:bool,result:bool){
    raw_row(h,label,u8::from(comp)|(u8::from(result)<<1))
}
thread_local!{static DOC_DONE:Cell<bool>=const{Cell::new(false)};}
pub(super) fn doc_after_processkey(h:HWND){
    let _error=PreserveError::new();
    if !scoped_route(h) || DOC_DONE.with(|cell|cell.replace(true)){return;}
    let bits=crate::events::ime_focus::observe_document(h);
    raw_row(h,"doc-after-processkey",bits);
}
pub(super) fn can_read_result(h:HWND)->bool {
    if !CONFIG.get().is_some_and(|c|c.compose) || !matches(h) {return false;}
    let _error=PreserveError::new();
    own(h) && scope() && unsafe{
        IsWindowVisible(h).as_bool() && GetFocus()==h && GetForegroundWindow()==h && GetActiveWindow()==h
            && (GetKeyboardLayout(0).0 as usize & 0xffff)==0x0804
            && GetPropW(h,w!("CoopTools.WU02.C19.ImeState")).0 as usize==2
    }
}
fn native_chain(h:HWND)->bool {
    if !matches(h){return false;}
    const ORDER:[&str;11]=["bound","activate-sync","attach-call","attach","attached-himc",
        "attached-release","native-setcontext","native-setcontext-return","native-setfocus","native-setfocus-return","tsf-confirmed"];
    BUF.with(|slot|slot.try_borrow().is_ok_and(|b|{
        !b.overflow && !b.finished && !b.detached && b.rows[..b.used].iter()
            .filter(|r|ORDER.contains(&r.1) || matches!(r.1,"timer150"|"late-sync"))
            .map(|r|(r.1,r.2)).eq(ORDER.into_iter().map(|n|(n,1)))
    }))
}
pub(super) fn native_edge(h:HWND,label:&'static str){
    // Called immediately before actual WndProc default processing, never fabricated by attachment helpers.
    if CONFIG.get().is_some() && matches(h) && own(h) && scope(){push(label,1);}
}
fn after_attach(h:HWND,associated:bool){
    unsafe{
        let focused=IsWindowVisible(h).as_bool()&&GetForegroundWindow()==h&&GetActiveWindow()==h&&GetFocus()==h;
        push("focus",focused as i64);
        if !focused{return;} // Never inspect another focus or a non-current input context.
        let layout=GetKeyboardLayout(0);
        push("lang",((layout.0 as usize)&0xffff)as i64);
        let ctx=ImmGetContext(h);
        push("himc",(!ctx.is_invalid())as i64);
        if ctx.is_invalid(){return;}
        let same=BEFORE_FOCUS.with(|key|key.get()!=0 && key.get()==ctx.0 as usize);
        push("same-himc",same as i64);
        let ctx=Associated{h,ctx,release:"release"};
        let opened=ImmGetOpenStatus(ctx.ctx).as_bool();push("open",opened as i64);
        let mut conversion=IME_CONVERSION_MODE::default();
        let ok=ImmGetConversionStatus(ctx.ctx,Some(&mut conversion),None).as_bool();
        push("conversion-ok",ok as i64);
        if ok {push("conversion",conversion.0 as i64);}
        drop(ctx);
        let released=BUF.with(|b|b.try_borrow().is_ok_and(|b|b.used>0 && matches!(b.rows[b.used-1], Row(_, "release", 1))));
        if associated && same && opened && ok && conversion.0&1!=0 && released && native_chain(h) {phase(h,1);}
    }
}
pub(super) fn api(h:HWND,name:&'static str,raw:i32){
    if CONFIG.get().is_none(){return;}
    let _error=PreserveError::new();
    // Only an actual SetTimer return may predate the action's identity bind.
    if name=="timer150" && !matches(h) {
        if own(h)&&scope(){let r=Row(qpc_now(),name,(raw!=0)as i64);
            BUF.with(|b|if let Ok(mut b)=b.try_borrow_mut(){if b.target==0&&!b.finished{b.pending=Some((h.0 as usize,r));}});}
        return;
    }
    if !matches(h) || !own(h) || !scope(){return;}
    if name=="probe-attached-himc" {
        let ctx=unsafe{ImmGetContext(h)};
        BEFORE_FOCUS.with(|key|key.set(0));
        push("attached-himc",(!ctx.is_invalid()) as i64);
        if !ctx.is_invalid(){
            let ok=unsafe{ImmReleaseContext(h,ctx)}.as_bool();
            push("attached-release",ok as i64);
            if ok{BEFORE_FOCUS.with(|key|key.set(ctx.0 as usize));}
        }
        return;
    }
    if name=="attach-checked"{after_attach(h,raw!=0);return;}
    if name=="tsf-doc"{
        push("tsf-confirmed",matches!(raw,9|11) as i64);
        let Some(cfg)=CONFIG.get()else{return;};
        if cfg.compose && cfg.tid==unsafe{GetCurrentThreadId()} && (0..=11).contains(&raw) {
            if let Ok(mut slot)=cfg.tsf.try_lock(){if let Some(mut file)=slot.take(){
                let _=writeln!(file,"v1 {} {} {} {} {} {}",cfg.hz,unsafe{GetCurrentProcessId()},
                    cfg.tid,h.0 as usize,qpc_now(),raw);
            }}
        }
        return;
    }
    if !matches!(name,"native-setcontext-return"|"native-setfocus-return"|"late-sync"|"activate-sync"|"timer150"|"attach-call"|"attach"|"detach"|"product-get"|"product-release"
        |"cfs-point"|"cfs-candidate"|"comp-applied"|"gcs-comp"|"result-applied"|"gcs-result"|"result-han-readback"){return;}
    push(name,(raw!=0)as i64);
    if raw!=0 && name=="comp-applied"{phase(h,2);}
    if raw!=0 && name=="result-han-readback"{phase(h,3);}
    if name=="detach"{BEFORE_FOCUS.with(|key|key.set(0));phase(h,0);}
    if name=="detach"{BUF.with(|b|if let Ok(mut b)=b.try_borrow_mut(){b.detached=true;});hidden_edge(h);}
}
pub(super) fn hidden_edge(h:HWND){
    let Some(cfg)=CONFIG.get()else{return};
    if !matches(h) || !BUF.with(|s|s.try_borrow().is_ok_and(|b|b.detached)) {return;}
    let _error=PreserveError::new();
    if !own(h)||!scope()||unsafe{IsWindowVisible(h).as_bool()}{return;}
    // IMM can dispatch nested messages. Claim the terminal sample without holding a borrow across any Win32 call.
    if !BUF.with(|s|s.try_borrow_mut().is_ok_and(|mut b| {
        if b.checking_hidden || b.finished {false} else {b.checking_hidden=true;true}
    })){return;}
    push("hidden",1);
    let ctx=unsafe{ImmGetContext(h)};
    push("hidden-himc",(!ctx.is_invalid())as i64);
    if !ctx.is_invalid(){drop(Associated{h,ctx,release:"hidden-release"});}
    push("end",1);
    BUF.with(|b|if let Ok(mut b)=b.try_borrow_mut(){b.finished=true;});
    if let Ok(mut slot)=cfg.file.try_lock(){slot.take();}
    if let Ok(mut slot)=cfg.route.try_lock(){slot.take();}
}

#[cfg(test)]
mod c21_journal_tests{
    use super::*;
    fn buffer()->Buffer{Buffer{target:99,pending:None,rows:[EMPTY;CAP],used:0,written:0,overflow:false,
        detached:false,checking_hidden:false,finished:false}}
    #[test] fn partial_then_terminal_writes_suffix_without_duplicate_header(){
        let mut b=buffer();let mut file=Vec::new();
        b.push(Row(10,"bound",1));append_pending(&mut b,&mut file,100,2,3).unwrap();
        assert_eq!(file,b"v1 100 2 3 99\ne 10 bound 1\n");
        append_pending(&mut b,&mut file,100,2,3).unwrap();
        b.push(Row(20,"end",1));append_pending(&mut b,&mut file,100,2,3).unwrap();
        assert_eq!(file,b"v1 100 2 3 99\ne 10 bound 1\ne 20 end 1\n");
    }
    #[test] fn overflow_has_no_terminal_evidence(){
        let mut b=buffer();let mut file=Vec::new();
        b.push(Row(10,"bound",1));append_pending(&mut b,&mut file,100,2,3).unwrap();
        for _ in 0..CAP{b.push(Row(11,"focus",1));}b.push(Row(12,"end",1));
        append_pending(&mut b,&mut file,100,2,3).unwrap();
        assert!(b.overflow);assert_eq!(file,b"v1 100 2 3 99\ne 10 bound 1\n");
    }
}
