// Purpose: prepare and retain only an owned TSF activation for warm-shell UI lifetime.
// Entry: prepare_current_ui_thread, called only by the warm-hidden GPUI shell bootstrap.
// Scope: existing STA and current Simplified Chinese layout, no window association or focus.
// Ownership: own TSF activation released at UI exit; detached IMM context freed immediately.
// Thread: same UI STA; no worker, timer or global configuration; one explicitly owned reference.
// Failure: return a fixed status; normal shell activation and first-key routing remain unchanged.
use std::{cell::{Cell, RefCell}, marker::PhantomData, rc::Rc};
use windows::{
    core::Interface,
    Win32::{
        Foundation::S_OK,
        System::{
            Com::{APTTYPE, APTTYPE_MAINSTA, APTTYPE_STA, APTTYPEQUALIFIER,
                CLSCTX_INPROC_SERVER, CoCreateInstance, CoGetApartmentType},
            Threading::GetCurrentThreadId,
        },
        UI::{
            Input::{Ime::{HIMC, ImmCreateContext, ImmDestroyContext}, KeyboardAndMouse::GetKeyboardLayout},
            TextServices::{CLSID_TF_ThreadMgr, ITfThreadMgr, ITfThreadMgrEx, TF_TMF_ACTIVATED},
        },
    },
};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Outcome { HeldActive, BorrowedActive, ScopeChanged, ManagerUnknown, ActivateFailed,
    ActivateUnconfirmed, ImmFailed, CleanupUnconfirmed }
impl Outcome {
    fn label(self) -> &'static str {
        match self {
            Self::HeldActive => "ime-thread-prewarm-held-active",
            Self::BorrowedActive => "ime-thread-prewarm-previously-active",
            Self::ScopeChanged => "ime-thread-prewarm-scope-changed",
            Self::ManagerUnknown => "ime-thread-prewarm-manager-unconfirmed",
            Self::ActivateFailed => "ime-thread-prewarm-activate-failed",
            Self::ActivateUnconfirmed => "ime-thread-prewarm-activate-unconfirmed",
            Self::ImmFailed => "ime-thread-prewarm-imm-failed",
            Self::CleanupUnconfirmed => "ime-thread-prewarm-cleanup-unconfirmed",
        }
    }
}

// Every successful HRESULT owes exactly one Deactivate on this thread.
// Only the documented S_OK confirms activation for preparation purposes.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Activated { Confirmed, OtherSuccess, Failed }

trait Backend {
    type Himc;
    fn same_scope(&self) -> bool;
    fn tsf_active(&self) -> Option<bool>;
    fn activate(&self) -> Activated;
    fn deactivate(&self) -> bool;
    fn create_context(&self) -> Option<Self::Himc>;
    fn destroy_context(&self, context: Self::Himc) -> bool;
}

struct Activation<B:Backend> { api: B, owned: bool }
impl<B:Backend> Activation<B> {
    fn finish(mut self) -> bool {
        !std::mem::take(&mut self.owned) || self.api.deactivate()
    }
}
impl<B:Backend> Drop for Activation<B> {
    fn drop(&mut self) {
        if std::mem::take(&mut self.owned) { let _ = self.api.deactivate(); }
    }
}

struct Context<'a, B:Backend> { api: &'a B, himc: Option<B::Himc> }
impl<B:Backend> Context<'_, B> {
    fn finish(mut self) -> bool {
        self.himc.take().is_none_or(|himc|self.api.destroy_context(himc))
    }
}
impl<B:Backend> Drop for Context<'_, B> {
    fn drop(&mut self) {
        if let Some(himc)=self.himc.take() { let _=self.api.destroy_context(himc); }
    }
}

fn prepare<B:Backend>(api: B) -> (Outcome, Option<Activation<B>>) {
    if !api.same_scope() { return (Outcome::ScopeChanged,None); }
    let Some(active)=api.tsf_active() else { return (Outcome::ManagerUnknown,None); };
    if !api.same_scope() { return (Outcome::ScopeChanged,None); }
    let (owned, confirmed)=if active {
        (false,true)
    } else {
        match api.activate() {
            Activated::Failed=>return (Outcome::ActivateFailed,None),
            Activated::Confirmed=>(true,true),
            Activated::OtherSuccess=>(true,false),
        }
    };
    let activation=Activation{ api, owned };
    let api=&activation.api;
    let result=if !confirmed {
        Outcome::ActivateUnconfirmed
    } else if !api.same_scope() {
        Outcome::ScopeChanged
    } else if let Some(himc)=api.create_context() {
        // No HWND is ever supplied to this detached context. It is not the
        // default per-thread HIMC, cannot receive typing, and is never retained.
        let context=Context{ api, himc:Some(himc) };
        if !context.finish() {
            Outcome::CleanupUnconfirmed
        } else if !api.same_scope() {
            Outcome::ScopeChanged
        } else if active {
            Outcome::BorrowedActive
        } else {
            Outcome::HeldActive
        }
    } else {
        Outcome::ImmFailed
    };
    if result==Outcome::HeldActive {
        // Only an owned documented S_OK activation with successfully destroyed
        // detached HIMC is transferred. All failure/borrowed paths release now.
        (result,Some(activation))
    } else if !activation.finish() {
        (Outcome::CleanupUnconfirmed,None)
    } else {
        (result,None)
    }
}

struct Native { manager: ITfThreadMgr, tid: u32, layout: usize }
impl Backend for Native {
    type Himc=HIMC;
    fn same_scope(&self) -> bool {
        unsafe { GetCurrentThreadId()==self.tid && GetKeyboardLayout(0).0 as usize==self.layout }
    }
    fn tsf_active(&self) -> Option<bool> {
        let extended=self.manager.cast::<ITfThreadMgrEx>().ok()?;
        let mut flags=0;
        let hr=unsafe { (Interface::vtable(&extended).GetActiveFlags)(extended.as_raw(), &mut flags) };
        (hr==S_OK).then_some(flags & TF_TMF_ACTIVATED!=0)
    }
    fn activate(&self) -> Activated {
        let mut client=0;
        let hr=unsafe { (Interface::vtable(&self.manager).Activate)(self.manager.as_raw(), &mut client) };
        if hr==S_OK { Activated::Confirmed }
        else if hr.is_ok() { Activated::OtherSuccess }
        else { Activated::Failed }
    }
    fn deactivate(&self) -> bool {
        debug_assert_eq!(unsafe { GetCurrentThreadId() }, self.tid);
        unsafe { (Interface::vtable(&self.manager).Deactivate)(self.manager.as_raw())==S_OK }
    }
    fn create_context(&self) -> Option<HIMC> {
        let context=unsafe { ImmCreateContext() };
        (!context.is_invalid()).then_some(context)
    }
    fn destroy_context(&self, context: HIMC) -> bool {
        debug_assert_eq!(unsafe { GetCurrentThreadId() }, self.tid);
        unsafe { ImmDestroyContext(context).as_bool() }
    }
}

struct Held { activation: Activation<Native>, note: fn(&'static str) }
thread_local! {
    static ATTEMPTED:Cell<bool>=const { Cell::new(false) };
    static HELD:RefCell<Option<Held>>=const { RefCell::new(None) };
}

/// Called on the owning STA before OLE teardown. Taking the slot before COM
/// ensures reentrant quit, run-scope unwind and platform Drop cannot double-release.
pub fn release_current_ui_thread() {
    let held=HELD.with_borrow_mut(|slot|slot.take());
    if let Some(Held{activation,note})=held {
        let label=if activation.finish() {
            "ime-thread-prewarm-exit-paired"
        } else {
            "ime-thread-prewarm-exit-cleanup-unconfirmed"
        };
        note(label);
    }
}

/// The original platform's run() owns this guard before calling the app's
/// launch callback. It is not Send, so its Drop executes on that UI thread.
pub(crate) struct RunScope(PhantomData<Rc<()>>);
impl Drop for RunScope {
    fn drop(&mut self) { release_current_ui_thread(); }
}
pub(crate) fn run_scope() -> RunScope { RunScope(PhantomData) }

/// Run once before any product window is created, on the application's existing
/// OLE-initialized UI STA. This is preparation, not proof of native composition.
pub fn prepare_current_ui_thread(note: fn(&'static str)) -> &'static str {
    let layout=unsafe { GetKeyboardLayout(0).0 as usize };
    let lang=layout & 0xffff;
    if lang != 0x0804 && !matches!(lang & 0x3ff, 0x04 | 0x11 | 0x12) {
        return "ime-thread-prewarm-skipped-layout";
    }
    let (mut apt,mut qualifier)=(APTTYPE::default(),APTTYPEQUALIFIER::default());
    if unsafe { CoGetApartmentType(&mut apt,&mut qualifier) }.is_err()
        || (apt!=APTTYPE_STA && apt!=APTTYPE_MAINSTA) {
        return "ime-thread-prewarm-skipped-apartment";
    }
    if ATTEMPTED.with(|attempted|attempted.replace(true)) {
        return "ime-thread-prewarm-skipped-repeat";
    }
    let tid=unsafe { GetCurrentThreadId() };
    let Ok(manager)=(unsafe {
        CoCreateInstance::<_,ITfThreadMgr>(&CLSID_TF_ThreadMgr,None,CLSCTX_INPROC_SERVER)
    }) else { return "ime-thread-prewarm-manager-unavailable"; };
    let (outcome,activation)=prepare(Native{manager,tid,layout});
    if let Some(activation)=activation {
        // ATTEMPTED is claimed before COM and work is same-thread; a previous
        // lease cannot coexist. Never hold a TLS borrow across a COM call.
        let mut pending=Some(Held{activation,note});
        HELD.with_borrow_mut(|held| { if held.is_none() { *held=pending.take(); } });
        if let Some(Held{activation,..})=pending {
            return if activation.finish() { "ime-thread-prewarm-slot-busy" }
                else { "ime-thread-prewarm-cleanup-unconfirmed" };
        }
    }
    outcome.label()
}

#[cfg(test)]
mod c31_prewarm_tests {
    use super::{Activated, Backend, Outcome, prepare};
    use std::{cell::{Cell,RefCell},rc::Rc};

    #[derive(Clone)]
    struct Mock {
        scope: Rc<Cell<bool>>, change_on_activate: bool, active: Option<bool>, activated: Activated,
        create: bool, destroy: bool, deactivate: bool, trace: Rc<RefCell<Vec<&'static str>>>,
    }
    impl Mock {
        fn good()->Self {
            Self{scope:Rc::new(Cell::new(true)),change_on_activate:false,active:Some(false),
                activated:Activated::Confirmed,create:true,destroy:true,deactivate:true,trace:Rc::new(RefCell::new(Vec::new()))}
        }
    }
    impl Backend for Mock {
        type Himc=u32;
        fn same_scope(&self)->bool { self.scope.get() }
        fn tsf_active(&self)->Option<bool> { self.trace.borrow_mut().push("flags");self.active }
        fn activate(&self)->Activated {
            self.trace.borrow_mut().push("activate");
            if self.change_on_activate { self.scope.set(false); }
            self.activated
        }
        fn deactivate(&self)->bool { self.trace.borrow_mut().push("deactivate");self.deactivate }
        fn create_context(&self)->Option<u32> { self.trace.borrow_mut().push("create");self.create.then_some(42) }
        fn destroy_context(&self,himc:u32)->bool { assert_eq!(himc,42);self.trace.borrow_mut().push("destroy");self.destroy }
    }

    #[test]
    fn c32_owned_lease_persists_until_exit_and_never_deactivates_borrowed_manager() {
        let b=Mock::good();let (outcome,lease)=prepare(b.clone());
        assert_eq!(outcome,Outcome::HeldActive);
        assert_eq!(&b.trace.borrow()[..], &["flags","activate","create","destroy"]);
        assert!(lease.unwrap().finish());
        assert_eq!(&b.trace.borrow()[..], &["flags","activate","create","destroy","deactivate"]);
        let mut b=Mock::good();b.active=Some(true);
        let (outcome,lease)=prepare(b.clone());
        assert_eq!(outcome,Outcome::BorrowedActive);
        assert!(lease.is_none());
        assert_eq!(&b.trace.borrow()[..], &["flags","create","destroy"]);
    }

    #[test]
    fn c31_unknown_or_failed_activation_never_prepares_or_deactivates() {
        let mut b=Mock::good();b.active=None;let (outcome,lease)=prepare(b.clone());assert_eq!(outcome,Outcome::ManagerUnknown);assert!(lease.is_none());
        assert_eq!(&b.trace.borrow()[..], &["flags"]);
        let mut b=Mock::good();b.activated=Activated::Failed;let (outcome,lease)=prepare(b.clone());assert_eq!(outcome,Outcome::ActivateFailed);assert!(lease.is_none());
        assert_eq!(&b.trace.borrow()[..], &["flags","activate"]);
        let mut b=Mock::good();b.activated=Activated::OtherSuccess;
        let (outcome,lease)=prepare(b.clone());assert_eq!(outcome,Outcome::ActivateUnconfirmed);assert!(lease.is_none());
        assert_eq!(&b.trace.borrow()[..], &["flags","activate","deactivate"]);
    }

    #[test]
    fn c31_scope_change_or_context_allocation_failure_still_balances_activate() {
        let mut b=Mock::good();b.change_on_activate=true;
        let (outcome,lease)=prepare(b.clone());assert_eq!(outcome,Outcome::ScopeChanged);assert!(lease.is_none());
        assert_eq!(&b.trace.borrow()[..], &["flags","activate","deactivate"]);
        let mut b=Mock::good();b.create=false;
        let (outcome,lease)=prepare(b.clone());assert_eq!(outcome,Outcome::ImmFailed);assert!(lease.is_none());
        assert_eq!(&b.trace.borrow()[..], &["flags","activate","create","deactivate"]);
    }

    #[test]
    fn c31_cleanup_failures_are_not_success_and_are_never_retried() {
        for deactivate in [true,false] {
            let mut b=Mock::good();b.destroy=false;b.deactivate=deactivate;
            let (outcome,lease)=prepare(b.clone());assert_eq!(outcome,Outcome::CleanupUnconfirmed);assert!(lease.is_none());
            assert_eq!(&b.trace.borrow()[..], &["flags","activate","create","destroy","deactivate"]);
        }
        let mut b=Mock::good();b.deactivate=false;
        let (outcome,lease)=prepare(b.clone());
        assert_eq!(outcome,Outcome::HeldActive);
        assert!(!lease.unwrap().finish());
        assert_eq!(&b.trace.borrow()[..], &["flags","activate","create","destroy","deactivate"]);
    }

    #[test]
    fn c32_unwind_or_drop_of_owned_lease_balances_once_even_if_layout_changes() {
        let b=Mock::good();let (outcome,lease)=prepare(b.clone());
        assert_eq!(outcome,Outcome::HeldActive);
        b.scope.set(false);
        drop(lease);
        assert_eq!(&b.trace.borrow()[..], &["flags","activate","create","destroy","deactivate"]);
    }
}
