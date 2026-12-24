/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Span.h>
#include <AK/StringView.h>
#include <LibWebView/Container.h>
#include <LibWebView/Forward.h>
#include <LibWebView/SiteAssociation.h>

// The Hub's side of the contextualIdentities API of extensions, which lists and changes the containers and the sites that
// open in them. An extension names a container by the ID of its cookie store, see ExtensionCookieStores.h.
// https://developer.mozilla.org/en-US/docs/Mozilla/Add-ons/WebExtensions/API/contextualIdentities
namespace WebView::ExtensionContainers {

void handle_request(Extension const&, ExtensionAPIReply reply, StringView function_name, StringView arguments_json);

// The containers or the associations of sites changed, whoever changed them. Fires contextualIdentities.onCreated,
// onUpdated, onSiteAssociationChanged and onRemoved for what changed, in this order, in the pages of each extension with
// the permission.
void containers_changed(ReadonlySpan<Container> before, ReadonlySpan<Container> after, ReadonlySpan<SiteAssociation> associations_before, ReadonlySpan<SiteAssociation> associations_after);

}
