/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibGC/Root.h>
#include <LibWeb/ARIA/Roles.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/DOM/Element.h>
#include <LibWeb/DOM/ShadowRoot.h>
#include <LibWeb/HTML/EventNames.h>
#include <LibWeb/HTML/Focus.h>
#include <LibWeb/HTML/FormAssociatedElement.h>
#include <LibWeb/HTML/HTMLButtonElement.h>
#include <LibWeb/HTML/HTMLInputElement.h>
#include <LibWeb/HTML/HTMLSelectElement.h>
#include <LibWeb/HTML/HTMLSummaryElement.h>
#include <LibWeb/HTML/HTMLTextAreaElement.h>
#include <LibWeb/HTML/LocalNavigable.h>
#include <LibWeb/HTML/NavigableContainer.h>
#include <LibWeb/HTML/RemoteNavigable.h>
#include <LibWeb/Layout/Node.h>
#include <LibWeb/Layout/Viewport.h>
#include <LibWeb/Page/EventHandler.h>
#include <LibWeb/Page/HintTargets.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/Painting/BoxViews.h>
#include <LibWeb/Painting/Scrolling.h>
#include <LibWebCommon/UIEvents/MouseButton.h>

namespace Web {

namespace {

struct Candidate {
    GC::Root<DOM::Element> element;
    WebView::HintTargetKind kind { WebView::HintTargetKind::Clickable };
    // The part of the element the viewport of the local root shows, in its visual viewport.
    CSSPixelRect visible_rect;
    bool is_link { false };
};

}

// The part of a rect in the visual viewport of the box's document that the viewport and the clips of the box's
// containing blocks leave.
static CSSPixelRect visible_part_in_document_viewport(Layout::Node const& layout_node, CSSPixelRect rect)
{
    auto visible = rect.intersected(CSSPixelRect { {}, layout_node.document().viewport_rect().size() });
    return Painting::visible_rect_in_containing_blocks(layout_node, visible, Layout::RustFFI::ViewportSpace::VisualViewport);
}

// The part of a rect in the visual viewport of the document that the documents around it show, in the visual viewport
// of the local root.
static CSSPixelRect visible_part_in_local_root(DOM::Document const& document, CSSPixelRect visible)
{
    for (auto navigable = document.navigable(); navigable && !navigable->is_local_root();) {
        auto container = navigable->container();
        if (!container)
            return {};
        // Each container's box is a read of the render state of its own document.
        Layout::ForcedReadScope container_read { container->document() };
        auto const* container_layout_node = container->layout_node(container_read);
        if (!container_layout_node || !Painting::is_navigable_container_viewport_paintable(*container_layout_node))
            return {};
        auto container_position = Painting::absolute_position(*container_layout_node);
        visible = Painting::rect_to_viewport(*container_layout_node, visible.translated(container_position), Layout::RustFFI::ViewportSpace::VisualViewport);
        auto container_rect = Painting::rect_to_viewport(*container_layout_node, Painting::absolute_rect(*container_layout_node), Layout::RustFFI::ViewportSpace::VisualViewport);
        visible.intersect(visible_part_in_document_viewport(*container_layout_node, container_rect));
        navigable = container->document().navigable();
    }
    return visible;
}

// Whether the element is clickable for what it is, rather than only for a click listener on it.
static bool is_clickable_without_listener(DOM::Element const& element)
{
    if (element.creates_a_hyperlink())
        return true;
    if (is<HTML::HTMLButtonElement>(element) || is<HTML::HTMLInputElement>(element) || is<HTML::HTMLSelectElement>(element)
        || is<HTML::HTMLTextAreaElement>(element) || is<HTML::HTMLSummaryElement>(element))
        return true;
    if (auto role = element.role_from_role_attribute_value(); role == ARIA::Role::button || role == ARIA::Role::link)
        return true;
    return false;
}

static bool is_clickable(DOM::Element const& element)
{
    return is_clickable_without_listener(element) || element.has_event_listener(HTML::EventNames::click);
}

// Whether a click listener is all that makes the element clickable, on the root, the body, or a box that fills about
// the whole viewport. Such a listener catches the clicks that bubble up from the page, and a hint for it would hide
// the hints of what is inside it.
static bool only_catches_clicks_from_page(DOM::Element const& element, CSSPixelRect visible_in_document, CSSPixelSize viewport_size)
{
    if (is_clickable_without_listener(element))
        return false;
    if (&element == element.document().document_element() || &element == element.document().body())
        return true;
    return visible_in_document.width().to_double() >= viewport_size.width().to_double() * 0.9
        && visible_in_document.height().to_double() >= viewport_size.height().to_double() * 0.9;
}

// Whether the keys may scroll the document a frame shows once the frame has focus. A document another process hosts
// can't be looked into, so it may be.
static bool shows_scrollable_document(DOM::Element const& element)
{
    auto const* container = as_if<HTML::NavigableContainer>(element);
    if (!container || container->suppresses_viewport_scrolling())
        return false;
    auto content_navigable = container->content_navigable();
    if (!content_navigable)
        return false;
    if (is<HTML::RemoteNavigable>(*content_navigable))
        return true;
    auto const* document = container->content_document_without_origin_check();
    if (!document || !document->is_fully_active() || !document->has_committed_viewport_box())
        return false;
    Layout::ForcedReadScope read { *document };
    auto const* viewport = document->layout_node(read);
    // NB: The viewport takes the overflow of the root or the body, so one that hides its overflow isn't scrolled by keys.
    return viewport && Painting::could_be_scrolled_by_wheel_event(*viewport);
}

static bool is_scrollable(DOM::Element const& element, Layout::Node const& layout_node)
{
    // A focused frame is scrolled in its own document, as its keys go there.
    if (shows_scrollable_document(element))
        return true;
    // NB: Keys the browser keeps from the page scroll the boxes of the top-level document only, besides the document
    //     of a focused frame, as every other document is presented in a compositor context of its own. A box in one
    //     of those would be a target that does nothing.
    auto navigable = element.document().navigable();
    if (!navigable || !navigable->is_top_level_traversable())
        return false;
    return !layout_node.is_viewport() && Painting::could_be_scrolled_by_wheel_event(layout_node);
}

static Optional<WebView::HintTargetKind> hint_target_kind(DOM::Element const& element, Layout::Node const& layout_node)
{
    // An editable element is a target if it is an editing host or a text control. Other elements inside an editing
    // host are not editable targets, but may still be clickable or scrollable ones.
    if (HTML::is_text_editable(element) && (element.is_editing_host() || !element.is_editable()))
        return WebView::HintTargetKind::Editable;
    if (is_clickable(element))
        return WebView::HintTargetKind::Clickable;
    if (is_scrollable(element, layout_node))
        return WebView::HintTargetKind::Scrollable;
    return {};
}

static void collect_candidates_in_document(DOM::Document& document, Vector<Candidate>& candidates)
{
    if (!document.is_fully_active() || !document.has_committed_viewport_box())
        return;
    Layout::ForcedReadScope read { document };
    document.for_each_shadow_including_inclusive_descendant([&](DOM::Node& node) {
        if (auto const* shadow_root = as_if<DOM::ShadowRoot>(node); shadow_root && shadow_root->is_user_agent_internal())
            return TraversalDecision::SkipChildrenAndContinue;
        auto* element = as_if<DOM::Element>(node);
        if (!element)
            return TraversalDecision::Continue;
        auto const* layout_node = element->layout_node(read);
        if (!layout_node || !Painting::has_committed_box(*layout_node))
            return TraversalDecision::Continue;
        if (element->is_inert() || element->is_actually_disabled())
            return TraversalDecision::Continue;
        auto kind = hint_target_kind(*element, *layout_node);
        if (!kind.has_value())
            return TraversalDecision::Continue;
        auto rect = Painting::rect_to_viewport(*layout_node, Painting::border_box_rect_of_fragments(*layout_node), Layout::RustFFI::ViewportSpace::VisualViewport);
        auto visible_in_document = visible_part_in_document_viewport(*layout_node, rect);
        // NB: A box that only catches clicks may still be one the keys scroll.
        if (*kind == WebView::HintTargetKind::Clickable && only_catches_clicks_from_page(*element, visible_in_document, document.viewport_rect().size())) {
            if (!is_scrollable(*element, *layout_node))
                return TraversalDecision::Continue;
            kind = WebView::HintTargetKind::Scrollable;
        }
        auto visible = visible_part_in_local_root(document, visible_in_document);
        if (visible.is_empty())
            return TraversalDecision::Continue;
        candidates.append({ GC::make_root(*element), *kind, visible, element->creates_a_hyperlink() });
        return TraversalDecision::Continue;
    });
}

// Whether a node a click hits is the element or inside it, or is in a document that the element, as a frame, shows. A
// click in a frame goes to the frame's document, not to an element around the frame.
static bool hit_is_in_element(DOM::Element const& element, DOM::Node const& hit)
{
    if (element.is_shadow_including_inclusive_ancestor_of(hit))
        return true;
    for (auto navigable = hit.document().navigable(); navigable;) {
        auto container = navigable->container();
        if (!container)
            return false;
        if (container.ptr() == &element)
            return true;
        navigable = container->document().navigable();
    }
    return false;
}

static Vector<Candidate> collect_candidates(Page& page)
{
    if (!page.has_local_traversable())
        return {};
    auto root = page.local_traversable();
    auto navigables = root->hosted_inclusive_descendant_navigables();
    for (auto& navigable : navigables) {
        if (auto document = navigable->active_document())
            document->update_layout(DOM::UpdateLayoutReason::VimHintTargets);
    }

    Vector<Candidate> candidates;
    for (auto& navigable : navigables) {
        if (auto document = navigable->active_document())
            collect_candidates_in_document(*document, candidates);
    }

    // An element counts only where it is what a click at its center would hit, and not covered there by another.
    candidates.remove_all_matching([&](Candidate const& candidate) {
        auto hit = root->event_handler().target_node_for_mouse_position(candidate.visible_rect.center());
        return !hit || !hit_is_in_element(*candidate.element, *hit);
    });
    return candidates;
}

Vector<WebView::HintTarget> collect_hint_targets(Page& page)
{
    Vector<WebView::HintTarget> targets;
    for (auto const& candidate : collect_candidates(page)) {
        targets.append({
            .node_id = candidate.element->unique_id(),
            .kind = candidate.kind,
            .rect = page.enclosing_device_rect(candidate.visible_rect),
            .is_link = candidate.is_link,
        });
    }
    return targets;
}

void activate_hint_target(Page& page, UniqueNodeID node_id, bool open_in_new_tab)
{
    auto candidates = collect_candidates(page);
    auto candidate = candidates.find_if([&](Candidate const& entry) { return entry.element->unique_id() == node_id; });
    if (candidate.is_end())
        return;
    GC::Ref<DOM::Element> element = *candidate->element;

    switch (candidate->kind) {
    case WebView::HintTargetKind::Clickable: {
        if (open_in_new_tab && candidate->is_link) {
            if (auto navigable = element->document().navigable())
                navigable->event_handler().run_activation_behavior(*element, UIEvents::MouseButton::Middle, 0);
            return;
        }
        auto position = page.css_to_device_point(candidate->visible_rect.center());
        page.handle_mousedown(position, position, UIEvents::MouseButton::Primary, UIEvents::MouseButton::Primary, 0, 1);
        page.handle_mouseup(position, position, UIEvents::MouseButton::Primary, 0, 0);
        return;
    }
    case WebView::HintTargetKind::Editable:
        HTML::run_focusing_steps(element.ptr(), nullptr, HTML::FocusTrigger::Key);
        return;
    case WebView::HintTargetKind::Scrollable: {
        // NB: The keys scroll the document of a focused frame, wherever it is hosted.
        if (is<HTML::NavigableContainer>(*element)) {
            HTML::run_focusing_steps(element.ptr(), nullptr, HTML::FocusTrigger::Key);
            return;
        }
        // NB: The keys scroll the boxes of the top-level document only while no frame has focus, so focus leaves a
        //     focused frame first. That lets go of a box a hint picked, so the box is picked after.
        auto root = page.local_traversable();
        if (page.focused_navigable().ptr() != root.ptr()) {
            if (auto focused_area = root->active_document()->focused_area())
                HTML::run_unfocusing_steps(focused_area);
        }
        root->event_handler().set_hint_scroll_target(element.ptr());
        page.invalidate_compositor_keyboard_scroll_state();
        return;
    }
    }
}

void clear_hint_scroll_target(Page& page)
{
    if (!page.has_local_traversable())
        return;
    auto& event_handler = page.local_traversable()->event_handler();
    if (!event_handler.hint_scroll_target())
        return;
    event_handler.set_hint_scroll_target(nullptr);
    page.invalidate_compositor_keyboard_scroll_state();
}

}
