/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

use crate::connection::Service;
use crate::ipc_types::{Native_Fields, hub_client::messages as events};
use crate::prompts::CaptureAuthorizer;
use crate::rust_panic::abort_on_panic;
use crate::view::{CanonicalTraversable, CppView, View};
use std::cell::{Cell, OnceCell, RefCell};
use std::collections::HashMap;
use std::ffi::c_void;
use std::rc::Rc;

unsafe extern "C" {
    pub fn hub_create_blank_view(source: *const CppView, session_key: *const c_void) -> u64;
    pub fn hub_encode_new_tab(view: *const CppView, activate: bool, output: *mut c_void);
}

struct NewTab {
    source: Option<View>,
}

// The Hub allocates IDs locally so it never waits for the UI to answer before returning to a caller.
#[derive(Default)]
pub(crate) struct IdAllocator(Cell<u64>);

impl IdAllocator {
    pub(crate) fn next(&self) -> u64 {
        let id = self.0.get().checked_add(1).expect("Exhausted Hub IDs");
        self.0.set(id);
        id
    }
}

// The browser outlives the UI connection. In headless mode it never has one.
#[derive(Default)]
pub struct Browser {
    views: RefCell<HashMap<u64, View>>,
    pub(crate) active_view: Cell<Option<u64>>,
    pub(crate) capture: OnceCell<CaptureAuthorizer>,
    translation_sessions: IdAllocator,
    spelling_documents: IdAllocator,
}

impl Browser {
    // Native callbacks can still run after the browsing context closes, until the UI destroys the view.
    pub(crate) fn owned_view(&self, id: u64) -> Option<View> {
        self.views.borrow().get(&id).cloned()
    }

    pub(crate) fn find(&self, id: u64) -> Option<View> {
        self.owned_view(id).filter(|view| !view.is_closed())
    }

    fn new_tab(&self, related: Option<u64>) -> Option<NewTab> {
        // The opening page determines the browsing session even if another tab is now active.
        // Never substitute the active tab for a page that has gone away.
        let source = match related {
            Some(id) => Some(self.find(id)?),
            None => self.active_view.get().and_then(|id| self.find(id)),
        };
        Some(NewTab { source })
    }

    pub(crate) fn tab(&self, id: u64) -> Option<View> {
        self.find(id).filter(View::is_tab)
    }

    pub(crate) fn accepting_input(&self, id: u64) -> Option<View> {
        // An extension popup being prepared must not receive input meant for what is still on the screen. A reply
        // to a dialog or picker opened by the page itself must still reach it.
        self.find(id).filter(View::accepts_input)
    }

    pub(crate) fn with_traversable(&self, id: u64) -> Option<View> {
        self.find(id).filter(View::has_traversable)
    }

    pub(crate) fn push_state(&self, id: u64) {
        if let Some(view) = self.find(id) {
            view.push_state();
        }
    }

    fn register(&self, id: u64, view: View, initialize: impl FnOnce(&View) -> bool) -> bool {
        // Initialization can call back into the browser. The view must already be visible to those callbacks.
        let previous = self.views.borrow_mut().insert(id, view.clone());
        assert!(previous.is_none());
        if !initialize(&view) {
            self.remove(id);
            return false;
        }
        self.views.borrow().contains_key(&id)
    }

    fn remove(&self, id: u64) {
        if self.active_view.get() == Some(id) {
            self.active_view.set(None);
        }
        // Destructors can call back into the browser or close other views.
        let removed = self.views.borrow_mut().remove(&id);
        drop(removed);
    }

    fn clear(&self) {
        self.active_view.set(None);
        let views = self.views.take();
        drop(views);
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn hub_create_browser() -> *const Browser {
    abort_on_panic(|| Rc::into_raw(Rc::new(Browser::default())))
}

/// # Safety
///
/// The main thread returns its reference from hub_create_browser after closing extension sidebars and popups.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn hub_destroy_browser(browser: *const Browser) {
    abort_on_panic(|| {
        // SAFETY: The caller hands back its reference exactly once.
        let browser = unsafe { Rc::from_raw(browser) };
        browser.clear();
    });
}

/// # Safety
///
/// The application gives the browser ownership of a newly allocated Hub::View with this ID. The optional
/// traversable, if present, must stay alive for the duration of initialization.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn hub_register_view(
    browser: &Browser,
    id: u64,
    native: crate::view::NativeView,
    traversable: *mut CanonicalTraversable,
) -> bool {
    abort_on_panic(|| {
        browser.register(id, View::new(native), |view| {
            // SAFETY: The view is registered and the traversable is lent by the caller.
            unsafe { view.initialize(traversable) }
        })
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn hub_remove_view(browser: &Browser, id: u64) {
    abort_on_panic(|| browser.remove(id));
}

#[unsafe(no_mangle)]
pub extern "C" fn hub_active_view(browser: &Browser) -> *mut CppView {
    abort_on_panic(|| {
        browser
            .active_view
            .get()
            .and_then(|id| browser.find(id))
            .map_or(std::ptr::null_mut(), |view| view.as_ptr())
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn hub_open_blank_new_tab(
    service: &Service,
    related_view_id: u64,
    activate: bool,
    session_key: *const c_void,
) -> *mut CppView {
    abort_on_panic(|| {
        // Zero is reserved for a missing view. The UI needs the opener only when the page provided one.
        let source_view_id = (related_view_id != 0).then_some(related_view_id);
        let Some(tab) = service.browser.new_tab(source_view_id) else {
            return std::ptr::null_mut();
        };
        let source = tab
            .source
            .as_ref()
            .map_or(std::ptr::null(), |view| view.as_ptr().cast_const());
        // SAFETY: The browser thread retains the source until the new view has been registered. The caller lends the
        // session key, which only C++ reads. Without one, the new view keeps the session of its source.
        let view_id = unsafe { hub_create_blank_view(source, session_key) };
        let Some(view) = service.browser.find(view_id) else {
            return std::ptr::null_mut();
        };
        service.post(events::AppOpenViewInNewTab {
            view_id,
            source_view_id,
            // SAFETY: The view is registered, and the encoder is lent for this call.
            fields: Native_Fields::from_cpp(|output| unsafe { hub_encode_new_tab(view.as_ptr(), activate, output) }),
        });
        view.as_ptr()
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn hub_create_translation_session_id(browser: &Browser) -> u64 {
    abort_on_panic(|| browser.translation_sessions.next())
}

#[unsafe(no_mangle)]
pub extern "C" fn hub_create_document_tag(browser: &Browser) -> i64 {
    abort_on_panic(|| i64::try_from(browser.spelling_documents.next()).expect("Exhausted spell checker document tags"))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn new_tabs_keep_the_session_of_their_opener_even_if_the_active_tab_changes() {
        // The new tab takes its session from the source view, so all that matters here is which view that is.
        let browser = Browser::default();
        let first = View::for_testing(|| {});
        let second = View::for_testing(|| {});
        assert!(browser.register(1, first.clone(), |_| true));
        assert!(browser.register(2, second.clone(), |_| true));
        let is_source = |related, view: &View| {
            browser
                .new_tab(related)
                .is_some_and(|tab| tab.source.unwrap().as_ptr() == view.as_ptr())
        };
        browser.active_view.set(Some(2));
        assert!(is_source(Some(1), &first));
        assert!(is_source(None, &second));
        browser.active_view.set(Some(1));
        assert!(is_source(None, &first));
        assert!(is_source(Some(2), &second));
        browser.remove(2);
        assert!(browser.new_tab(Some(2)).is_none());
    }

    #[test]
    fn a_view_is_registered_during_initialization_and_removed_on_failure() {
        let browser = Browser::default();
        let destroyed = Rc::new(Cell::new(false));
        let view = View::for_testing({
            let destroyed = destroyed.clone();
            move || destroyed.set(true)
        });
        assert!(!browser.register(41, view, |_| {
            assert!(browser.find(41).is_some());
            false
        }));
        assert!(browser.find(41).is_none());
        assert!(destroyed.get());
    }

    #[test]
    fn closing_a_browsing_context_stops_routing_without_destroying_the_view() {
        let browser = Browser::default();
        let destroyed = Rc::new(Cell::new(false));
        let view = View::for_testing({
            let destroyed = destroyed.clone();
            move || destroyed.set(true)
        });
        assert!(browser.register(41, view, |_| true));
        browser.active_view.set(Some(41));
        assert!(!hub_active_view(&browser).is_null());

        crate::view::hub_did_close_browsing_context(&browser, 41);
        assert!(browser.find(41).is_none());
        assert!(browser.owned_view(41).is_some());
        assert!(hub_active_view(&browser).is_null());
        assert!(browser.new_tab(Some(41)).is_none());
        assert!(!destroyed.get());

        browser.remove(41);
        assert!(destroyed.get());
    }

    #[test]
    fn removing_a_view_during_a_command_defers_its_destruction_until_the_command_returns() {
        let browser = Rc::new(Browser::default());
        let other = View::for_testing(|| {});
        assert!(browser.register(43, other, |_| true));
        let view = View::for_testing({
            let browser = Rc::downgrade(&browser);
            move || browser.upgrade().unwrap().remove(43)
        });
        assert!(browser.register(42, view, |_| true));
        browser.active_view.set(Some(42));

        let current = browser.find(42).unwrap();
        browser.remove(42);
        assert!(browser.find(42).is_none());
        assert!(browser.active_view.get().is_none());
        assert!(browser.find(43).is_some());
        drop(current);
        assert!(browser.find(43).is_none());
    }
}
