// Purpose: reconcile a visible IMM attachment with this focused text window's existing TSF document.
// Entry: after_native_focus on synchronous activation; after_attach on delayed fallback.
// Scope: a visible, exact active/foreground/focused HWND on the original GUI thread and 0804 layout.
// Ownership: borrow only the running thread manager; never activate it, create documents or replace a foreign focus.
// Thread: UI thread, bounded document enumeration; no background thread, timer or retained COM reference.
// Failure: missing, foreign, ambiguous or changed evidence leaves TSF and Win32 focus untouched.
use std::ffi::c_void;
use windows::{
    core::{HRESULT, Interface, IUnknown, PCWSTR, s},
    Win32::{
        Foundation::{FreeLibrary, HMODULE, HWND, S_FALSE, S_OK},
        System::{LibraryLoader::{GetModuleHandleExW, GetProcAddress}, SystemInformation::GetSystemDirectoryW,
                 Threading::{GetCurrentProcessId, GetCurrentThreadId}},
        UI::{Input::{Ime::{ImmGetContext, ImmReleaseContext}, KeyboardAndMouse::{GetActiveWindow, GetFocus, GetKeyboardLayout}},
             TextServices::{ITfDocumentMgr, ITfThreadMgr},
             WindowsAndMessaging::{GetForegroundWindow, GetWindowThreadProcessId, IsIconic, IsWindowVisible}},
    },
};

// Stable diagnostic enums, no document pointer, keyboard data or HWND is exported.
#[repr(i32)]
#[derive(Copy, Clone, Debug, PartialEq, Eq)]
enum Outcome { Ineligible=0, NoManager=1, AlreadyFocused=2, OtherFocus=3, QueryUnknown=4,
    NoDocument=5, UncertainDocuments=6, Changed=7, SetFailed=8, Confirmed=9, Unconfirmed=10, Refreshed=11 }
#[derive(Copy, Clone, PartialEq, Eq)]
enum Focus { Empty, Target, Other, Unknown }
// Unlike the classifier, this owns the actual GetFocus interface reference.
// No unrelated document enumeration is necessary to reaffirm that exact target.
enum Current<D> { Empty, Target(D), Other, Unknown }

trait Backend {
    type Document;
    fn eligible(&self) -> bool;
    fn instant(&self) -> bool; // no COM, IMM, input-handler callbacks or message dispatch
    fn current(&self) -> Current<Self::Document>;
    fn focus(&self, expected:Option<&Self::Document>) -> Focus;
    // Raw final snapshot; hold the matching returned interface through the write.
    // No new QI, active-view lookup or Release on a success path to SetFocus.
    fn pin_current(&self, expected:&Self::Document) -> Option<Self::Document>;
    fn unique(&self) -> Result<Self::Document, Outcome>;
    fn same_doc(&self, a:&Self::Document, b:&Self::Document) -> bool;
    fn set(&self, doc:&Self::Document) -> bool;
}

/// Every COM query can dispatch. Validate identity, eligibility and empty focus again at the write.
#[cfg(test)]
fn reconcile<B:Backend>(api:&B) -> Outcome { reconcile_activation(api,false) }

fn reconcile_activation<B:Backend>(api:&B, refresh:bool) -> Outcome {
    if !api.eligible() { return Outcome::Ineligible; }
    match api.current() {
        Current::Target(doc) if refresh=>{
            // Reaffirm the actual current GetFocus document whose active view is
            // this HWND. A different document in this thread may lack a view;
            // enumeration is necessary only when selecting from EMPTY focus.
            // All possibly reentrant IMM/COM/GPUI queries precede the final pin.
            if !api.eligible() || api.focus(Some(&doc))!=Focus::Target || !api.instant(){return Outcome::Changed;}
            // The active-view and canonical-IUnknown proof above may itself dispatch
            // COM calls. Confirm the exact typed interface pointer in a final raw
            // snapshot. A different interface is insufficient proof, even if it
            // previously queried to the same HWND or IUnknown.
            let Some(held)=api.pin_current(&doc) else{return Outcome::Changed;};
            if !api.instant(){return Outcome::Changed;}
            let set=api.set(&doc);
            drop(held); // Release can dispatch; only after SetFocus.
            if !set{return Outcome::SetFailed;}
            if api.focus(Some(&doc))!=Focus::Target{return Outcome::Unconfirmed;}
            let Some(after)=api.pin_current(&doc) else{return Outcome::Unconfirmed;};
            if !api.instant(){return Outcome::Unconfirmed;}
            // Keep this proof interface live until after the final local checks.
            // Its release is not a second focus write.
            drop(after);
            return Outcome::Refreshed;
        }
        Current::Target(_)=>return Outcome::AlreadyFocused, Current::Other=>return Outcome::OtherFocus,
        Current::Unknown=>return Outcome::QueryUnknown, Current::Empty=>{},
    }
    let first=match api.unique(){Ok(x)=>x,Err(reason)=>return reason};
    if !api.eligible(){return Outcome::Changed;}
    let second=match api.unique(){Ok(x)=>x,Err(_)=>return Outcome::Changed};
    // eligible() calls into the text handler/IMM and can reenter. It must run before the
    // last TSF GetFocus. Between S_FALSE+NULL and SetFocus use non-dispatching checks only.
    if !api.same_doc(&first,&second) || !api.eligible() || api.focus(None)!=Focus::Empty || !api.instant(){return Outcome::Changed;}
    if !api.set(&second){return Outcome::SetFailed;}
    if api.focus(Some(&second))==Focus::Target {
        // The active view and QI proof can reenter even on the initially-empty
        // path. Do not publish Confirmed without the same exact raw identity
        // snapshot used for a refresh, held through the non-dispatching checks.
        if let Some(held)=api.pin_current(&second) {
            if api.instant() {
                drop(held);
                return Outcome::Confirmed;
            }
        }
    }
    Outcome::Unconfirmed
}

struct Module(HMODULE);
impl Drop for Module {fn drop(&mut self){let _=unsafe{FreeLibrary(self.0)};}}
struct LocalManager { mgr: ITfThreadMgr, _module: Module } // COM releases before module reference.
impl LocalManager {
    fn existing() -> Option<Self> {
        let mut path=[0u16;512];
        let n=unsafe{GetSystemDirectoryW(Some(&mut path))} as usize;
        let suffix:Vec<u16>="\\msctf.dll\0".encode_utf16().collect();
        if n==0 || n+suffix.len()>path.len(){return None;}
        path[n..n+suffix.len()].copy_from_slice(&suffix);
        let mut m=HMODULE::default();
        unsafe{
            // Absolute System32 path; only a reference to an already loaded module, never load a TIP.
            GetModuleHandleExW(0,PCWSTR(path.as_ptr()),&mut m).ok()?;
            let module=Module(m);
            let proc=GetProcAddress(m,s!("TF_GetThreadMgr"))?;
            type Get=unsafe extern "system" fn(*mut *mut c_void)->HRESULT;
            let get:Get=std::mem::transmute(proc);
            let mut p=std::ptr::null_mut();
            if get(&mut p)!=S_OK || p.is_null(){return None;}
            Some(Self{mgr:ITfThreadMgr::from_raw(p),_module:module})
        }
    }
}

fn view_window(doc:&ITfDocumentMgr) -> Option<HWND>{
    let h=unsafe{doc.GetTop().ok()?.GetActiveView().ok()?.GetWnd().ok()?};
    (!h.is_invalid()).then_some(h)
}
// Read-only one-shot facts from this same UI thread's existing focus document.
// Bits: manager, focused document, top context, active view, exact bound window.
// Never activate, set focus, enumerate document content, or serialize interfaces.
pub(crate) fn observe_document(h:HWND)->u8{
    if !window_scope(h){return 0;}
    let Some(local)=LocalManager::existing() else{return 0;};
    unsafe{
        let Ok(doc)=local.mgr.GetFocus() else{return 1;};
        let Ok(ctx)=doc.GetTop() else{return 3;};
        let Ok(view)=ctx.GetActiveView() else{return 7;};
        if view.GetWnd().is_ok_and(|w|w==h) && window_scope(h){31}else{15}
    }
}
const DOC_CAP:usize=8;
// A null or unresolved view is not a disproof of a match. Never select from an incomplete set.
fn select_unique<D>(mut next:impl FnMut()->Result<Option<(D,bool)>,()>) -> Result<D,Outcome>{
    let mut found=None;
    for i in 0..=DOC_CAP {
        match next().map_err(|_|Outcome::UncertainDocuments)? {
            None=>return found.ok_or(Outcome::NoDocument),
            Some(_) if i==DOC_CAP=>return Err(Outcome::UncertainDocuments),
            Some((doc,true))=>{
                if found.is_some(){return Err(Outcome::UncertainDocuments);}found=Some(doc);
            }
            Some((_,false))=>{},
        }
    }
    Err(Outcome::UncertainDocuments)
}

fn is_cjk_layout(lang_id:usize)->bool {
    lang_id==0x0804 || matches!(lang_id & 0x3ff, 0x04 | 0x11 | 0x12)
}

fn window_scope(h:HWND)->bool{
    let mut pid=0;
    unsafe{
        GetWindowThreadProcessId(h,Some(&mut pid))==GetCurrentThreadId() && pid==GetCurrentProcessId()
            && IsWindowVisible(h).as_bool() && !IsIconic(h).as_bool() && GetForegroundWindow()==h
            && GetActiveWindow()==h && GetFocus()==h && is_cjk_layout(GetKeyboardLayout(0).0 as usize & 0xffff)
    }
}
struct Native<'a,F,L>{ h:HWND, manager:&'a ITfThreadMgr, same_input:F, state_live:L }
impl<F:Fn()->bool,L:Fn()->bool> Backend for Native<'_,F,L> {
    type Document=ITfDocumentMgr;
    fn eligible(&self)->bool{(self.same_input)() && window_scope(self.h)}
    fn instant(&self)->bool{(self.state_live)() && window_scope(self.h)}
    fn current(&self)->Current<ITfDocumentMgr>{
        unsafe{
            // The windows-rs convenience wrapper collapses S_FALSE+NULL into an error.
            // Check the real HRESULT and out pointer: E_FAIL is NOT permission to set focus.
            let mut p=std::ptr::null_mut();
            let hr=(Interface::vtable(self.manager).GetFocus)(self.manager.as_raw(),&mut p);
            if hr==S_FALSE && p.is_null(){return Current::Empty;}
            if hr!=S_OK || p.is_null(){return Current::Unknown;}
            let doc=ITfDocumentMgr::from_raw(p);
            match view_window(&doc){
                Some(h) if h==self.h=>Current::Target(doc),
                Some(_)=>Current::Other, None=>Current::Unknown,
            }
        }
    }
    fn focus(&self, expected:Option<&ITfDocumentMgr>)->Focus{
        match self.current(){
            Current::Target(doc) if expected.is_none_or(|d|self.same_doc(d,&doc))=>Focus::Target,
            Current::Target(_)|Current::Other=>Focus::Other,
            Current::Empty=>Focus::Empty, Current::Unknown=>Focus::Unknown,
        }
    }
    fn pin_current(&self, expected:&ITfDocumentMgr)->Option<ITfDocumentMgr>{
        unsafe{
            let mut p=std::ptr::null_mut();
            let hr=(Interface::vtable(self.manager).GetFocus)(self.manager.as_raw(),&mut p);
            if hr!=S_OK || p.is_null(){return None;}
            let exact=p==expected.as_raw();
            // Adopt the returned reference without invoking COM. On the success
            // path its Drop/Release belongs *after* the eventual SetFocus.
            let held=ITfDocumentMgr::from_raw(p);
            if exact{Some(held)}else{None}
        }
    }
    fn unique(&self)->Result<ITfDocumentMgr,Outcome>{
        let list=unsafe{self.manager.EnumDocumentMgrs()}.map_err(|_|Outcome::UncertainDocuments)?;
        let mut inspected=0;
        select_unique(||{
            let mut item=[None];let mut fetched=0;
            unsafe{list.Next(&mut item,&mut fetched)}.map_err(|_|())?;
            match (fetched,item[0].take()){
                (0,None)=>Ok(None),
                (1,Some(doc)) if inspected<DOC_CAP=>{
                    inspected+=1;let h=view_window(&doc).ok_or(())?;Ok(Some((doc,h==self.h)))
                }
                _=>Err(()),
            }
        })
    }
    fn same_doc(&self,a:&ITfDocumentMgr,b:&ITfDocumentMgr)->bool{
        match(a.cast::<IUnknown>(),b.cast::<IUnknown>()){(Ok(x),Ok(y))=>x.as_raw()==y.as_raw(),_=>false}
    }
    fn set(&self,doc:&ITfDocumentMgr)->bool{
        unsafe{
            let mut prev=std::ptr::null_mut();
            let _=(Interface::vtable(self.manager).AssociateFocus)(
                self.manager.as_raw(),self.h,doc.as_raw(),&mut prev);
            let ok=(Interface::vtable(self.manager).SetFocus)(self.manager.as_raw(),doc.as_raw())==S_OK;
            if !prev.is_null(){drop(ITfDocumentMgr::from_raw(prev));}
            ok
        }
    }
}
pub(super) fn after_attach(h:HWND, state_live:impl Fn()->bool, wants_text:impl Fn()->bool)->i32 {
    after(h,state_live,wants_text,false)
}
pub(super) fn after_native_focus(h:HWND, state_live:impl Fn()->bool, wants_text:impl Fn()->bool)->i32 {
    after(h,state_live,wants_text,true)
}
fn after(h:HWND,state_live:impl Fn()->bool,wants_text:impl Fn()->bool,refresh:bool)->i32 {
    if !state_live() || !window_scope(h) || !wants_text(){return Outcome::Ineligible as i32;}
    let initial=unsafe{ImmGetContext(h)};
    if initial.is_invalid() || !unsafe{ImmReleaseContext(h,initial)}.as_bool(){return Outcome::Ineligible as i32;}
    let Some(local)=LocalManager::existing() else{return Outcome::NoManager as i32;};
    let same_input=||{
        if !state_live() || !window_scope(h) || !wants_text(){return false;}
        let current=unsafe{ImmGetContext(h)};
        !current.is_invalid() && unsafe{ImmReleaseContext(h,current)}.as_bool() && current==initial
    };
    reconcile_activation(&Native{h,manager:&local.mgr,same_input,state_live:&state_live},refresh) as i32
}

#[cfg(test)]
mod c21_tests {
    use super::*;
    use std::cell::{Cell,RefCell};
    use std::collections::VecDeque;
    #[test] fn only_unique_and_complete_window_scan_matches() {
        let select=|items:Vec<Result<(u32,bool),()>>|{
            let mut it=items.into_iter();select_unique(||it.next().transpose())
        };
        assert_eq!(select(vec![]),Err(Outcome::NoDocument));
        assert_eq!(select(vec![Ok((1,false))]),Err(Outcome::NoDocument));
        assert_eq!(select(vec![Ok((1,false)),Ok((2,true))]),Ok(2));
        assert_eq!(select(vec![Ok((1,true)),Ok((2,true))]),Err(Outcome::UncertainDocuments));
        assert_eq!(select(vec![Ok((1,true)),Err(())]),Err(Outcome::UncertainDocuments));
        assert_eq!(select(vec![Ok((1,false));9]),Err(Outcome::UncertainDocuments));
    }
    struct Mock { eligible:RefCell<VecDeque<bool>>, focus:RefCell<VecDeque<Focus>>,
        docs:RefCell<VecDeque<Result<u32,Outcome>>>, sets:Cell<usize>, set_ok:bool,
        instant:RefCell<VecDeque<bool>>, actual_doc:u32, order:RefCell<Vec<&'static str>>,
        raw_doc:Cell<u32>, switch_during_view:Cell<bool>, switch_during_initial_view:Cell<bool> }
    impl Mock {
        fn good()->Self{Self{eligible:RefCell::new([true;4].into()),focus:RefCell::new(
            [Focus::Empty,Focus::Empty,Focus::Target].into()),docs:RefCell::new([Ok(2),Ok(2)].into()),
            sets:Cell::new(0),set_ok:true,instant:RefCell::new([true;5].into()),actual_doc:2,raw_doc:Cell::new(2),switch_during_view:Cell::new(false),switch_during_initial_view:Cell::new(false),
            order:RefCell::new(Vec::new())}}
    }
    impl Backend for Mock {
        type Document=u32;
        fn eligible(&self)->bool{self.order.borrow_mut().push("eligible");self.eligible.borrow_mut().pop_front().unwrap()}
        fn instant(&self)->bool{self.order.borrow_mut().push("instant");self.instant.borrow_mut().pop_front().unwrap()}
        fn current(&self)->Current<u32>{
            self.order.borrow_mut().push("focus");
            match self.focus.borrow_mut().pop_front().unwrap(){
                Focus::Target=>{
                    let held=self.actual_doc;
                    if self.switch_during_initial_view.replace(false){self.raw_doc.set(3);}
                    Current::Target(held)
                }
                Focus::Other=>Current::Other, Focus::Empty=>Current::Empty, Focus::Unknown=>Current::Unknown,
            }
        }
        fn focus(&self,expected:Option<&u32>)->Focus{
            self.order.borrow_mut().push(if expected.is_some(){"verify-document"}else{"focus"});
            let f=self.focus.borrow_mut().pop_front().unwrap();
            if f==Focus::Target && expected.is_some() && self.switch_during_view.replace(false){
                self.raw_doc.set(3); // actual focus switched after the view proof began
            }
            if f==Focus::Target && expected.is_some_and(|d|*d!=self.actual_doc){Focus::Other}else{f}
        }
        fn pin_current(&self,expected:&u32)->Option<u32>{
            self.order.borrow_mut().push("pin-current");
            (*expected==self.raw_doc.get()).then_some(*expected)
        }
        fn unique(&self)->Result<u32,Outcome>{self.docs.borrow_mut().pop_front().unwrap()}
        fn same_doc(&self,a:&u32,b:&u32)->bool{a==b}
        fn set(&self,_:&u32)->bool{self.order.borrow_mut().push("set");self.sets.set(self.sets.get()+1);self.set_ok}
    }
    #[test] fn exact_empty_focus_is_repaired_once_and_confirmed(){
        let b=Mock::good();assert_eq!(reconcile(&b),Outcome::Confirmed);assert_eq!(b.sets.get(),1);
        assert_eq!(&b.order.borrow()[..], &["eligible","focus","eligible","eligible","focus","instant","set","verify-document","pin-current","instant"]);
    }
    #[test] fn c28_refresh_current_ignores_unrelated_unresolvable_documents(){
        let b=Mock::good();
        *b.focus.borrow_mut()=[Focus::Target,Focus::Target,Focus::Target].into();
        // A second document in this thread may have no resolvable active view.
        // Current target refresh must not enumerate even once (an old unique()
        // attempt sees this explicit UncertainDocuments sentinel).
        *b.docs.borrow_mut()=[Err(Outcome::UncertainDocuments)].into();
        assert_eq!(reconcile_activation(&b,true),Outcome::Refreshed);
        assert_eq!(b.sets.get(),1);
        assert_eq!(b.docs.borrow().len(),1);
    }
    #[test] fn c28_initial_view_reentry_cannot_replace_a_different_doc_on_same_hwnd(){
        let b=Mock::good();
        *b.focus.borrow_mut()=[Focus::Target,Focus::Target,Focus::Target].into();
        b.switch_during_initial_view.set(true);
        assert_eq!(reconcile_activation(&b,true),Outcome::Changed);
        assert_eq!(b.sets.get(),0);
        assert_eq!(b.raw_doc.get(),3);
    }
    #[test] fn c27_initially_empty_focus_never_confirms_a_reentrant_document_switch(){
        let b=Mock::good();
        b.switch_during_view.set(true);
        // SetFocus can legitimately succeed while post-set COM proof dispatches
        // an unrelated document onto this HWND. That write is not a successful
        // terminal receipt and must not authorize a retry or phase1.
        assert_eq!(reconcile_activation(&b,true),Outcome::Unconfirmed);
        assert_eq!(b.sets.get(),1);
        assert_eq!(b.raw_doc.get(),3);
        assert!(b.order.borrow().contains(&"pin-current"));
    }
    #[test] fn c27_refresh_requires_the_exact_current_document_before_and_after_set(){
        let b=Mock::good();
        *b.focus.borrow_mut()=[Focus::Target,Focus::Target,Focus::Target].into();
        assert_eq!(reconcile_activation(&b,true),Outcome::Refreshed);
        assert_eq!(b.sets.get(),1);
        let b=Mock::good();
        *b.focus.borrow_mut()=[Focus::Target,Focus::Other].into();
        assert_eq!(reconcile_activation(&b,true),Outcome::Changed);
        assert_eq!(b.sets.get(),0);
        let b=Mock::good();
        *b.focus.borrow_mut()=[Focus::Target,Focus::Target].into();
        b.instant.borrow_mut()[0]=false;
        assert_eq!(reconcile_activation(&b,true),Outcome::Changed);
        assert_eq!(b.sets.get(),0);
    }
    #[test] fn c27_same_hwnd_foreign_switch_during_com_view_proof_never_sets_focus(){
        let b=Mock::good();
        *b.focus.borrow_mut()=[Focus::Target,Focus::Target,Focus::Target].into();
        b.switch_during_view.set(true);
        // GetTop/GetActiveView/GetWnd or QI may dispatch and replace the view's
        // document; a stale matching HWND must not authorize a focus write.
        assert_eq!(reconcile_activation(&b,true),Outcome::Changed);
        assert_eq!(b.raw_doc.get(),3);
        assert_eq!(b.sets.get(),0);
    }
    #[test] fn no_existing_or_unknown_focus_is_replaced(){
        for (state,out) in [(Focus::Target,Outcome::AlreadyFocused),(Focus::Other,Outcome::OtherFocus),(Focus::Unknown,Outcome::QueryUnknown)]{
            let b=Mock::good();b.focus.borrow_mut()[0]=state;assert_eq!(reconcile(&b),out);assert_eq!(b.sets.get(),0);
        }
    }
    #[test] fn stale_window_docs_scope_or_focus_prevent_mutation(){
        for i in 0..3{
            let b=Mock::good();b.eligible.borrow_mut()[i]=false;
            assert_eq!(reconcile(&b),if i==0{Outcome::Ineligible}else{Outcome::Changed});assert_eq!(b.sets.get(),0);
        }
        let b=Mock::good();b.docs.borrow_mut()[1]=Ok(3);assert_eq!(reconcile(&b),Outcome::Changed);assert_eq!(b.sets.get(),0);
        let b=Mock::good();b.focus.borrow_mut()[1]=Focus::Other;assert_eq!(reconcile(&b),Outcome::Changed);assert_eq!(b.sets.get(),0);
        for i in 0..2{
            let b=Mock::good();b.docs.borrow_mut()[i]=Err(Outcome::NoDocument);
            assert_eq!(reconcile(&b),if i==0{Outcome::NoDocument}else{Outcome::Changed});assert_eq!(b.sets.get(),0);
        }
    }
    #[test] fn last_revalidation_is_non_dispatching_and_verifies_actual_document(){
        let b=Mock::good();b.instant.borrow_mut()[0]=false;assert_eq!(reconcile(&b),Outcome::Changed);assert_eq!(b.sets.get(),0);
        let mut b=Mock::good();b.actual_doc=3;assert_eq!(reconcile(&b),Outcome::Unconfirmed);assert_eq!(b.sets.get(),1);
        let b=Mock::good();b.instant.borrow_mut()[1]=false;assert_eq!(reconcile(&b),Outcome::Unconfirmed);assert_eq!(b.sets.get(),1);
    }
    #[test] fn failed_or_unconfirmed_set_is_never_retried(){
        let mut b=Mock::good();b.set_ok=false;assert_eq!(reconcile(&b),Outcome::SetFailed);assert_eq!(b.sets.get(),1);
        let b=Mock::good();b.focus.borrow_mut()[2]=Focus::Empty;assert_eq!(reconcile(&b),Outcome::Unconfirmed);assert_eq!(b.sets.get(),1);
    }
    #[test] fn cjk_ime_layouts_are_recognized_without_opening_latin_layouts(){
        for lang in [0x0804,0x0404,0x0c04,0x1004,0x0411,0x0412]{assert!(is_cjk_layout(lang));}
        for lang in [0x0000,0x0409,0x0809,0x0407,0x040c]{assert!(!is_cjk_layout(lang));}
    }
}
