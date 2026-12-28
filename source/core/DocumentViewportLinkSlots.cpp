// ============================================================================
// DocumentViewport - Link object controls and position links
// ============================================================================
// Floating link object bar, link slot activation, position-link navigation and pairing.
// ============================================================================

// ============================================================================
// DocumentViewport - Implementation
// ============================================================================
// Part of the new SpeedyNote document architecture (Phase 1.3.1)
// ============================================================================

#include "DocumentViewport.h"
#include "ViewportObjectHelpers.h"
#include "../gpu/GpuTileGeometry.h"
#include "DarkModeUtils.h"
#include "ObjectConstraints.h"      // Page containment for inserted objects
#include "TouchGestureHandler.h"
// Note: ShortcutManager.h no longer needed here - all shortcuts handled by MainWindow
#include "MarkdownNote.h"           // Phase M.2: For markdown note creation
#include "../ui/MenuPopup.h"
#include "../layers/VectorLayer.h"
#include "../pdf/PdfProvider.h"     // Use abstract interface, not concrete impl
#include "../objects/ImageObject.h"
#include "../objects/LinkObject.h"
#include "../objects/OcrTextObject.h"  // Phase 1D: OCR text object deletion
#include "../objects/TextBoxObject.h"
#include "../ui/banners/MissingPdfBanner.h"  // Phase R.3: Missing PDF notification
#include "../ui/panels/InlineTextBoxEditor.h"
#include "../ui/panels/LinkObjectBar.h"
#include "../ui/panels/TextBoxFormatBar.h"
#include "../ui/panels/LaserOverlay.h"
#include "../ui/panels/ZoomWindowPanel.h"
#include "../ui/widgets/ActionBarButton.h"
#include "../gpu/GpuBackgroundScene.h"
#include "../gpu/GpuRenderingStatus.h"
#ifdef SPEEDYNOTE_HAS_QUICK
#include "../gpu/GpuBackgroundItem.h"
#include "../gpu/GpuOverlayWidget.h"
#include <QQuickWidget>
#include <QQuickWindow>
#include <QSGRendererInterface>
#endif
#ifdef Q_OS_IOS
#include "../ios/IOSTouchTracker.h"
#endif

#include "../../markdown/qmarkdowntextedit.h"

#include <QPainter>
#include <QPaintEvent>
#include <QRegion>
#include <QResizeEvent>
#include <QMouseEvent>
#include <QContextMenuEvent>
#include <QTabletEvent>
#include <QWheelEvent>
#include <QKeyEvent>
#include <QTouchEvent>
#include <QNativeGestureEvent>  // macOS trackpad pinch-to-zoom
#include "../compat/qt_compat.h"  // Qt5/Qt6 input device shims
#include <QtMath>     // For qPow
#include <QtConcurrent>   // For async PDF rendering
#include <QThreadStorage> // For thread-local PDF provider caching
#include <cmath>      // For std::floor, std::ceil
#include <algorithm>  // For std::remove_if
#include <limits>
#include <climits>    // For INT_MIN (Phase O3.5.5: affinity filtering)
#include <set>        // For touched-container tracking (Phase M.9)
#include <QDateTime>  // For timestamp
#include <QUuid>      // For stroke IDs
#include <QAtomicInt>
#include <QSet>       // For efficient ID lookup in eraseAt
#include <QCursor>    // Eraser ring cursor pixmap
#include <QThread>    // GUI-thread check when caching GPU scene revisions
#include <cstdlib>    // For std::malloc / std::free in the GPU raster pool
#include <cstring>    // For std::memcpy in makeGpuTileWritable
#include <mutex>
#include <QClipboard>     // For clipboard access (O2.4)
#include <QGuiApplication> // For clipboard access (O2.4)
#include <QScreen>         // For refresh rate in the perf HUD context
#include <QApplication>    // For focusWidget() - text input focus check
#include <QLineEdit>       // For text input focus check
#include <QTextEdit>       // For text input focus check
#include <QPlainTextEdit>  // For text input focus check
#include <QSignalBlocker>
#include <QFontMetrics>   // Pasted text auto-width measurement
#include <QElapsedTimer>  // For double/triple click detection (Phase A)
#include <QBuffer>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QMimeData>      // For clipboard content type check (O2.4)
#include <QSettings>      // Lasso mode persistence
#include <QCryptographicHash>  // Universal paste clipboard fingerprint
#include <QDragEnterEvent> // Plan D2: cross-document page-transfer drops
#include <QDragMoveEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include "PageTransferMime.h"

#include <QFileDialog>    // For insertImageFromDialog (Phase C.0.5)
#include <QDesktopServices>  // For opening URLs (Phase C.4.3)
#include <QUrl>              // For URL handling (Phase C.4.3)
#include <QTextDocument>
#include <QTextCursor>
#include <QAbstractTextDocumentLayout>
#include <QRegularExpression>
#include <QMenu>             // For addLinkToSlot menu (Phase C.5.3 - temporary)
#include "../ui/ThemeColors.h"
#include <QInputDialog>      // For URL input dialog (Phase C.5.3 - temporary)


// ===== LinkObject floating controls =====

bool DocumentViewport::linkObjectBarHasFocus() const
{
    return m_linkObjectBar && m_linkObjectBar->controlHasFocus();
}

LinkObject* DocumentViewport::selectedLinkForBar() const
{
    if (!m_document || m_selectedObjects.size() != 1)
        return nullptr;
    InsertedObject* selected = m_selectedObjects.first();
    if (!selected || selected->type() != QLatin1String("link"))
        return nullptr;
    return static_cast<LinkObject*>(selected);
}

void DocumentViewport::ensureLinkObjectBar()
{
    if (m_linkObjectBar)
        return;

    m_linkObjectBar = new LinkObjectBar(this);
    m_linkObjectBar->setDarkMode(m_isDarkMode);
    m_linkObjectBar->hide();

    connect(m_linkObjectBar, &LinkObjectBar::slotActivated,
            this, &DocumentViewport::activateLinkSlot);
    connect(m_linkObjectBar, &LinkObjectBar::slotCleared,
            this, &DocumentViewport::clearLinkSlot);
    connect(m_linkObjectBar, &LinkObjectBar::pairingCancelRequested,
            this, &DocumentViewport::cancelPositionLinkPairing);
    connect(m_linkObjectBar, &LinkObjectBar::linkObjectColorChanged,
            this, &DocumentViewport::setSelectedLinkColor);
    connect(m_linkObjectBar, &LinkObjectBar::regionColorChanged,
            this, &DocumentViewport::setSelectedLinkRegionColor);
    connect(m_linkObjectBar, &LinkObjectBar::regionStyleChanged,
            this, &DocumentViewport::setSelectedLinkRegionStyle);
    connect(m_linkObjectBar, &LinkObjectBar::linkObjectDescriptionChanged,
            this, &DocumentViewport::setSelectedLinkDescription);
    connect(m_linkObjectBar, &LinkObjectBar::adjustToggled,
            this, [this](bool adjusting) {
        if (adjusting) {
            if (!beginHighlightAdjust()) {
                // Nothing to adjust; put the toggle back rather than leaving it
                // stuck on with no session behind it.
                syncLinkObjectBar();
            }
        } else {
            commitHighlightAdjust();
        }
    });
}

void DocumentViewport::syncLinkObjectBar()
{
    LinkObject* link = selectedLinkForBar();
    if (!link) {
        // Discard rather than commit: the selection has already moved on by the
        // time this runs, so confirming here would write the text onto whatever
        // object is selected now. The selection-mutating call sites commit
        // first, while the correct object is still selected.
        closeLinkObjectBarPopups(false);
        if (m_linkObjectBar)
            m_linkObjectBar->hide();
        return;
    }

    ensureLinkObjectBar();

    LinkSlotState states[LinkObject::SLOT_COUNT];
    for (int i = 0; i < LinkObject::SLOT_COUNT; ++i) {
        switch (link->linkSlots[i].type) {
            case LinkSlot::Type::Empty:    states[i] = LinkSlotState::Empty; break;
            case LinkSlot::Type::Position: states[i] = LinkSlotState::Position; break;
            case LinkSlot::Type::Url:      states[i] = LinkSlotState::Url; break;
            case LinkSlot::Type::Markdown: states[i] = LinkSlotState::Markdown; break;
        }
    }

    // An armed slot is still Empty on disk, so the pending look is applied here
    // rather than being derivable from the slot's type.
    int armedSlot = -1;
    if (isPairingOrigin(link, &armedSlot)
        && armedSlot >= 0 && armedSlot < LinkObject::SLOT_COUNT
        && states[armedSlot] == LinkSlotState::Empty) {
        states[armedSlot] = LinkSlotState::PendingOrigin;
    }

    // Which slots would take a second slot with them if cleared. Read straight
    // off the slot rather than resolving the partner, so selecting an
    // annotation never loads another page just to build its bar; the clear
    // itself does the real verification.
    bool paired[LinkObject::SLOT_COUNT];
    for (int i = 0; i < LinkObject::SLOT_COUNT; ++i) {
        const LinkSlot& s = link->linkSlots[i];
        paired[i] = s.type == LinkSlot::Type::Position
                    && !s.targetObjectId.isEmpty()
                    && s.targetSlotIndex >= 0;
    }
    m_linkObjectBar->setSlotPaired(paired);

    // hasRegion drives which colour the single swatch edits and whether the
    // style dropdown shows; regionAdjustable additionally requires the object
    // to be unlocked, since Adjust moves the region's bounding box.
    const bool hasRegion = !link->region.isEmpty();
    m_linkObjectBar->setValues(states, link->iconColor, link->description,
                               hasRegion && !link->locked,
                               m_adjustSession.active
                                   && m_adjustSession.objectId == link->id,
                               hasRegion,
                               link->region.color,
                               static_cast<int>(link->region.style));
    m_linkObjectBar->show();
    updateLinkObjectBarGeometry();
    m_linkObjectBar->raise();
}

void DocumentViewport::updateLinkObjectBarGeometry()
{
    if (!m_linkObjectBar || m_linkObjectBar->isHidden())
        return;
    LinkObject* link = selectedLinkForBar();
    if (!link) {
        m_linkObjectBar->hide();
        return;
    }

    const QRectF unrotated = objectBoundsInViewport(link);
    if (unrotated.isEmpty())
        return;
    placeFloatingBar(m_linkObjectBar,
                     rotatedViewportBounds(unrotated, unrotated.center(),
                                           link->rotation));
}

void DocumentViewport::closeLinkObjectBarPopups(bool acceptPreview)
{
    if (m_linkObjectBar)
        m_linkObjectBar->closePopups(acceptPreview);
}

void DocumentViewport::refreshLinkObjectBar()
{
    syncLinkObjectBar();
}

void DocumentViewport::setSelectedLinkColor(const QColor& color)
{
    LinkObject* link = selectedLinkForBar();
    if (!link || !color.isValid() || link->iconColor == color)
        return;

    link->iconColor = color;
    // Keeps the marker cache in sync so the scroll-bar tick colour survives
    // this page being evicted later.
    markLinkContainerDirtyAndRefreshOutline(link);

    emit documentModified();
    emit linkObjectAppearanceChanged(link->id, link->description, color);
    update();
}

LinkObject* DocumentViewport::selectedHighlightForAppearance() const
{
    // No `locked` check on purpose: the flag means "cannot be moved/resized/
    // deleted" (InsertedObject.h), and recolouring is none of the three. The
    // icon-tint path has never checked it either. Adjust does gate on it,
    // because re-ranging moves the object.
    LinkObject* link = selectedLinkForBar();
    if (!link || link->region.isEmpty())
        return nullptr;
    return link;
}

void DocumentViewport::finishRegionAppearanceChange(LinkObject* link,
                                                    const HighlightRegion& oldRegion,
                                                    const QColor& oldIconColor)
{
    // The badge is derived from the mark at creation, so it keeps following it:
    // a green highlight wearing the badge of the yellow it used to be reads as
    // a bug.
    link->iconColor = badgeTintForHighlight(link->region.color);

    markLinkContainerDirtyAndRefreshOutline(link);

    // Inside an Adjust session every gesture writes straight into the object
    // and one entry is pushed at the end, so an appearance change made
    // mid-session rides along rather than interleaving an entry of its own.
    const bool inSession =
        m_adjustSession.active && m_adjustSession.objectId == link->id;
    if (!inSession) {
        int pageIndex = -1;
        Document::TileCoord tileCoord{};
        resolveRegionContainer(link, &pageIndex, nullptr, &tileCoord);
        // Geometry is untouched, so the object cannot have changed tile and
        // neither maxObjectExtent nor the tile margin can need recomputing.
        pushObjectRegionChangeUndo(link, oldRegion, link->position, link->size,
                                   oldIconColor, pageIndex, tileCoord, tileCoord);
        if (!m_document->isEdgeless() && pageIndex >= 0) {
            m_pendingThumbnailPages.insert(pageIndex);
            emit pageModified(pageIndex);
        }
    }

    emit documentModified();
    // Appearance only: the set of annotations is unchanged, so rebuilding the
    // notes sidebar would collapse its expanded subtrees for nothing.
    emit linkObjectAppearanceChanged(link->id, link->description, link->iconColor);
    update();
}

void DocumentViewport::setSelectedLinkRegionColor(const QColor& color)
{
    LinkObject* link = selectedHighlightForAppearance();
    if (!link || !color.isValid())
        return;

    QColor stored = color;
    stored.setAlpha(HighlightRegion::DEFAULT_OPACITY);
    if (link->region.color == stored)
        return;

    const HighlightRegion oldRegion = link->region;
    const QColor oldIconColor = link->iconColor;
    link->region.color = stored;
    finishRegionAppearanceChange(link, oldRegion, oldIconColor);
}

void DocumentViewport::setSelectedLinkRegionStyle(int style)
{
    if (style < static_cast<int>(HighlightRegion::Style::None)
        || style > static_cast<int>(HighlightRegion::Style::DottedUnderline)) {
        return;
    }

    LinkObject* link = selectedHighlightForAppearance();
    if (!link)
        return;

    const auto newStyle = static_cast<HighlightRegion::Style>(style);
    if (link->region.style == newStyle)
        return;

    const HighlightRegion oldRegion = link->region;
    const QColor oldIconColor = link->iconColor;
    link->region.style = newStyle;
    finishRegionAppearanceChange(link, oldRegion, oldIconColor);
}

void DocumentViewport::setSelectedLinkDescription(const QString& description)
{
    LinkObject* link = selectedLinkForBar();
    if (!link || link->description == description)
        return;

    link->description = description;
    // This is the only path a user can type a description through, so it is
    // also where the auto-derived / hand-written distinction is recorded.
    // Clearing the text back to empty gives up the claim again.
    link->descriptionUserEdited = !description.isEmpty();
    markLinkContainerDirtyAndRefreshOutline(link);

    emit documentModified();
    emit linkObjectAppearanceChanged(link->id, description, link->iconColor);
    update();
}

void DocumentViewport::beginTextBoxFormatInteraction()
{
    if (m_textBoxFormatTransaction.active)
        return;
    TextBoxObject* textBox = selectedTextBoxForFormatting();
    if (!textBox)
        return;

    TextBoxFormatTransaction transaction;
    transaction.document = m_document;
    transaction.objectId = textBox->id;
    transaction.startState = textBox->captureState();
    if (!locateTextBoxObject(textBox, transaction.pageIndex,
                             transaction.tileCoord)) {
        return;
    }
    transaction.attachedToInlineEdit =
        m_inlineEditSession.active
        && m_inlineEditSession.document == m_document
        && m_inlineEditSession.objectId == textBox->id;

    if (textBox->usesLegacyLayout())
        textBox->upgradeToCurrentLayout();
    transaction.lastAcceptedState = textBox->captureState();
    transaction.dirtyViewport = objectBoundsInViewport(textBox);
    transaction.active = true;
    m_textBoxFormatTransaction = transaction;
    if (m_textBoxFormatBar)
        m_textBoxFormatBar->setValues(transaction.lastAcceptedState);
}

void DocumentViewport::preserveTextBoxTopAnchor(
    const TextBoxState& previous, TextBoxState& candidate)
{
    auto rotatedPoint = [](const TextBoxState& state,
                           const QPointF& localPoint) {
        const QPointF center(
            state.size.width() / 2.0, state.size.height() / 2.0);
        const QPointF delta = localPoint - center;
        const qreal radians = qDegreesToRadians(state.rotation);
        return state.position + center + QPointF(
            delta.x() * qCos(radians) - delta.y() * qSin(radians),
            delta.x() * qSin(radians) + delta.y() * qCos(radians));
    };
    const QPointF anchoredTopLeft =
        rotatedPoint(previous, QPointF(0.0, 0.0));
    const QPointF candidateCenter(
        candidate.size.width() / 2.0,
        candidate.size.height() / 2.0);
    const QPointF candidateDelta = -candidateCenter;
    const qreal radians = qDegreesToRadians(candidate.rotation);
    const QPointF rotatedCandidateDelta(
        candidateDelta.x() * qCos(radians)
            - candidateDelta.y() * qSin(radians),
        candidateDelta.x() * qSin(radians)
            + candidateDelta.y() * qCos(radians));
    candidate.position =
        anchoredTopLeft - candidateCenter - rotatedCandidateDelta;
}

void DocumentViewport::applyTextBoxFormatPreview(
    TextBoxFormatChange change, const QVariant& value)
{
    if (!m_textBoxFormatTransaction.active)
        beginTextBoxFormatInteraction();
    TextBoxObject* textBox = resolveTextBoxFormatTarget();
    if (!textBox)
        return;

    const TextBoxState previous =
        m_textBoxFormatTransaction.lastAcceptedState;
    const QRectF oldBounds = objectBoundsInViewport(textBox);
    textBox->applyState(previous);

    switch (change) {
        case TextBoxFormatChange::FontSize:
            textBox->fontSize = qMax<qreal>(1.0, value.toReal());
            break;
        case TextBoxFormatChange::FontFamily:
            textBox->fontFamily = value.toString();
            break;
        case TextBoxFormatChange::Alignment:
            textBox->alignment =
                static_cast<TextAlignment>(value.toInt());
            break;
        case TextBoxFormatChange::FontColor:
            textBox->fontColor = value.value<QColor>();
            break;
        case TextBoxFormatChange::BackgroundColor:
            textBox->backgroundColor = value.value<QColor>();
            break;
        case TextBoxFormatChange::BackgroundOpacity: {
            QColor color = textBox->backgroundColor;
            color.setAlpha(qBound(0, value.toInt(), 255));
            textBox->backgroundColor = color;
            break;
        }
        case TextBoxFormatChange::Border:
            textBox->showBorder = value.toBool();
            break;
    }

    textBox->reflowToWidth(previous.size.width());
    TextBoxState candidate = textBox->captureState();
    preserveTextBoxTopAnchor(previous, candidate);

    if (!textBoxGeometryProposalAllowed(
            m_textBoxFormatTransaction.startState, candidate,
            m_textBoxFormatTransaction.pageIndex)) {
        textBox->applyState(previous);
        if (m_textBoxFormatBar)
            m_textBoxFormatBar->setValues(previous);
        showObjectGeometryFeedback(
            tr("Text box cannot grow beyond the page"), oldBounds);
        updateInlineTextEditorGeometry();
        updateTextBoxFormatBarGeometry();
        return;
    }

    textBox->applyState(candidate);
    m_textBoxFormatTransaction.lastAcceptedState = candidate;
    if (m_textBoxFormatTransaction.attachedToInlineEdit)
        m_inlineEditSession.lastAcceptedState = candidate;
    m_textBoxFormatTransaction.dirtyViewport =
        m_textBoxFormatTransaction.dirtyViewport
            .united(oldBounds)
            .united(objectBoundsInViewport(textBox));
    updateInlineTextEditorGeometry();
    updateTextBoxFormatBarGeometry();
    update(m_textBoxFormatTransaction.dirtyViewport
               .adjusted(-10.0, -10.0, 10.0, 10.0)
               .toAlignedRect());
}

void DocumentViewport::markTextBoxFormatCommitted(
    int pageIndex, Document::TileCoord tileCoord)
{
    if (!m_document)
        return;
    if (m_document->isEdgeless()) {
        m_document->markTileDirty(tileCoord);
    } else if (pageIndex >= 0) {
        m_document->markPageDirty(pageIndex);
        m_pendingThumbnailPages.insert(pageIndex);
        emit pageModified(pageIndex);
    }
    emit documentModified();
    emit textBoxLayoutCommitted();
}

void DocumentViewport::finishTextBoxFormatInteraction(bool accept)
{
    if (!m_textBoxFormatTransaction.active)
        return;

    TextBoxObject* textBox = resolveTextBoxFormatTarget();
    const TextBoxFormatTransaction transaction =
        m_textBoxFormatTransaction;
    m_textBoxFormatTransaction.clear();
    if (!textBox) {
        syncTextBoxFormatBar();
        return;
    }

    if (!accept) {
        textBox->applyState(transaction.startState);
        if (transaction.attachedToInlineEdit)
            m_inlineEditSession.lastAcceptedState =
                transaction.startState;
    } else if (transaction.attachedToInlineEdit) {
        m_inlineEditSession.lastAcceptedState =
            textBox->captureState();
    } else if (!textBoxStatesEqual(
                   transaction.startState,
                   textBox->captureState())) {
        const Document::TileCoord oldTile = transaction.tileCoord;
        Document::TileCoord newTile = oldTile;
        if (m_document->isEdgeless()) {
            relocateObjectsToCorrectTiles();
            int ignoredPage = -1;
            locateTextBoxObject(textBox, ignoredPage, newTile);
        }
        pushObjectTextEditUndo(
            textBox, transaction.startState, textBox->captureState(),
            transaction.pageIndex, oldTile, newTile);
        if (m_document->isEdgeless() && oldTile != newTile)
            m_document->markTileDirty(oldTile);
        markTextBoxFormatCommitted(
            transaction.pageIndex, newTile);
    }

    if (m_textBoxFormatBar)
        m_textBoxFormatBar->setValues(textBox->captureState());
    updateInlineTextEditorGeometry();
    updateTextBoxFormatBarGeometry();
    const QRectF dirty = transaction.dirtyViewport
        .united(objectBoundsInViewport(textBox))
        .adjusted(-10.0, -10.0, 10.0, 10.0);
    update(dirty.toAlignedRect());
}

void DocumentViewport::closeTextBoxFormatPopups(bool acceptPreview)
{
    if (m_textBoxFormatBar)
        m_textBoxFormatBar->closePopups(acceptPreview);
}

bool DocumentViewport::textBoxStatesEqual(const TextBoxState& lhs,
                                          const TextBoxState& rhs)
{
    return lhs.text == rhs.text
        && lhs.fontFamily == rhs.fontFamily
        && qAbs(lhs.fontSize - rhs.fontSize) < 0.001
        && lhs.fontColor == rhs.fontColor
        && lhs.backgroundColor == rhs.backgroundColor
        && lhs.alignment == rhs.alignment
        && lhs.showBorder == rhs.showBorder
        && lhs.textLayoutVersion == rhs.textLayoutVersion
        && QLineF(lhs.position, rhs.position).length() < 0.001
        && qAbs(lhs.size.width() - rhs.size.width()) < 0.001
        && qAbs(lhs.size.height() - rhs.size.height()) < 0.001
        && qAbs(lhs.rotation - rhs.rotation) < 0.001;
}

TextBoxObject* DocumentViewport::resolveInlineTextBox() const
{
    if (!m_inlineEditSession.active || !m_document
        || m_inlineEditSession.document != m_document) {
        return nullptr;
    }

    Page* container = nullptr;
    if (m_document->isEdgeless()) {
        container = m_document->getTile(
            m_inlineEditSession.tileCoord.first,
            m_inlineEditSession.tileCoord.second);
    } else if (m_inlineEditSession.pageIndex >= 0
               && m_inlineEditSession.pageIndex
                    < m_document->pageCount()) {
        container = m_document->page(m_inlineEditSession.pageIndex);
    }
    if (!container)
        return nullptr;

    InsertedObject* object =
        container->objectById(m_inlineEditSession.objectId);
    if (!object || object->type() != QLatin1String("textbox"))
        return nullptr;
    return static_cast<TextBoxObject*>(object);
}

QRectF DocumentViewport::inlineTextEditorRect(TextBoxObject* textBox) const
{
    if (!textBox)
        return QRectF();

    const QRectF outer = objectBoundsInViewport(textBox);
    if (outer.isEmpty())
        return QRectF();

    const qreal padding =
        TextBoxObject::CONTENT_PADDING * m_zoomLevel;
    QRectF content = outer.adjusted(
        padding, padding, -padding, -padding);
    if (content.width() < 4.0)
        content.setWidth(4.0);
    if (content.height() < 4.0)
        content.setHeight(4.0);

    return rotatedViewportBounds(content, outer.center(),
                                 textBox->rotation);
}

void DocumentViewport::updateInlineTextEditorGeometry()
{
    if (!m_inlineTextBoxEditor || !m_inlineEditSession.active)
        return;

    TextBoxObject* textBox = resolveInlineTextBox();
    if (!textBox) {
        m_inlineTextBoxEditor->hide();
        m_inlineEditSession.clear();
        const bool hadSelection = !m_selectedObjects.isEmpty();
        m_selectedObjects.clear();
        m_hoveredObject = nullptr;
        if (hadSelection)
            emit objectSelectionChanged();
        update();
        return;
    }

    m_inlineTextBoxEditor->configure(
        textBox->captureState(), m_zoomLevel, m_isDarkMode);
    QRect geometry = inlineTextEditorRect(textBox)
        .adjusted(-1.0, -1.0, 1.0, 1.0).toAlignedRect();
    geometry.setWidth(qMax(8, geometry.width()));
    geometry.setHeight(qMax(8, geometry.height()));
    m_inlineTextBoxEditor->setGeometry(geometry);
    m_inlineTextBoxEditor->raise();
}

void DocumentViewport::startInlineTextEdit(TextBoxObject* textBox,
                                           bool newBox)
{
    if (!textBox || !m_document
        || textBox->type() != QLatin1String("textbox")) {
        return;
    }

    if (m_inlineEditSession.active) {
        if (m_inlineEditSession.objectId == textBox->id)
            return;
        commitInlineTextEdit();
    }
    if (!m_selectedObjects.contains(textBox)) {
        deselectAllObjects();
        selectObject(textBox, false);
    }

    InlineTextEditSession session;
    session.document = m_document;
    session.objectId = textBox->id;
    session.newBox = newBox;
    session.startState = textBox->captureState();

    if (m_document->isEdgeless()) {
        bool found = false;
        for (const auto& coord : m_document->allLoadedTileCoords()) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (tile && tile->objectById(textBox->id)) {
                session.tileCoord = coord;
                found = true;
                break;
            }
        }
        if (!found)
            return;
    } else {
        session.pageIndex = pageIndexForObject(textBox);
        if (session.pageIndex < 0)
            return;
    }

    if (textBox->usesLegacyLayout())
        textBox->upgradeToCurrentLayout();
    session.lastAcceptedState = textBox->captureState();
    session.active = true;
    m_inlineEditSession = session;
    syncTextBoxFormatBar();

    ensureInlineTextBoxEditor();

    m_inlineTextBoxEditor->configure(
        session.lastAcceptedState, m_zoomLevel, m_isDarkMode);
    m_inlineTextBoxEditor->setText(session.lastAcceptedState.text);
    updateInlineTextEditorGeometry();
    m_inlineTextBoxEditor->show();
    m_inlineTextBoxEditor->raise();
    m_inlineTextBoxEditor->editor()->setFocus(Qt::OtherFocusReason);
    updateTextBoxFormatBarGeometry();
    update();
}

void DocumentViewport::handleInlineTextSourceChanged(
    const QString& source)
{
    if (m_revertingInlineText || !m_inlineEditSession.active
        || !m_inlineTextBoxEditor) {
        return;
    }

    TextBoxObject* textBox = resolveInlineTextBox();
    if (!textBox) {
        m_inlineTextBoxEditor->hide();
        m_inlineEditSession.clear();
        const bool hadSelection = !m_selectedObjects.isEmpty();
        m_selectedObjects.clear();
        m_hoveredObject = nullptr;
        if (hadSelection)
            emit objectSelectionChanged();
        update();
        return;
    }

    const QTextCursor cursorBeforeChange =
        m_inlineTextBoxEditor->takeCursorBeforeLastChange();
    const QRectF oldBounds = objectBoundsInViewport(textBox);
    const TextBoxState previous =
        m_inlineEditSession.lastAcceptedState;

    textBox->applyState(previous);
    textBox->text = source;
    textBox->reflowToWidth(previous.size.width());
    TextBoxState candidate = textBox->captureState();

    // Preserve the local top-left point in world/container coordinates while
    // content-derived height changes around the object's rotation center.
    preserveTextBoxTopAnchor(previous, candidate);

    if (!textBoxGeometryProposalAllowed(
            previous, candidate, m_inlineEditSession.pageIndex)) {
        textBox->applyState(previous);
        m_revertingInlineText = true;
        const int documentLength = previous.text.size();
        QTextCursor restored(
            m_inlineTextBoxEditor->editor()->document());
        const int anchor =
            qBound(0, cursorBeforeChange.anchor(), documentLength);
        const int position =
            qBound(0, cursorBeforeChange.position(), documentLength);
        restored.setPosition(anchor);
        restored.setPosition(position, QTextCursor::KeepAnchor);
        m_inlineTextBoxEditor->setText(previous.text, &restored);
        m_revertingInlineText = false;
        showObjectGeometryFeedback(
            tr("Text box cannot grow beyond the page"),
            oldBounds);
        updateInlineTextEditorGeometry();
        return;
    }

    textBox->applyState(candidate);
    m_inlineEditSession.lastAcceptedState = candidate;
    updateInlineTextEditorGeometry();
    updateTextBoxFormatBarGeometry();
    const QRectF dirty = oldBounds.united(
        objectBoundsInViewport(textBox))
        .adjusted(-8.0, -8.0, 8.0, 8.0);
    update(dirty.toAlignedRect());
}

void DocumentViewport::markInlineTextEditCommitted()
{
    if (!m_document || !m_inlineEditSession.active)
        return;

    if (m_document->isEdgeless()) {
        m_document->markTileDirty(m_inlineEditSession.tileCoord);
    } else if (m_inlineEditSession.pageIndex >= 0) {
        m_document->markPageDirty(m_inlineEditSession.pageIndex);
        m_pendingThumbnailPages.insert(
            m_inlineEditSession.pageIndex);
        emit pageModified(m_inlineEditSession.pageIndex);
    }
    emit documentModified();
    emit textBoxLayoutCommitted();
}

void DocumentViewport::removeUncommittedInlineTextBox()
{
    if (!m_document || !m_inlineEditSession.active)
        return;

    TextBoxObject* textBox = resolveInlineTextBox();
    const QRectF dirty = textBox
        ? objectBoundsInViewport(textBox)
            .adjusted(-12.0, -12.0, 12.0, 12.0)
        : QRectF();
    const QString objectId = m_inlineEditSession.objectId;
    m_selectedObjects.removeAll(textBox);
    if (m_hoveredObject == textBox)
        m_hoveredObject = nullptr;

    if (m_document->isEdgeless()) {
        Page* tile = m_document->getTile(
            m_inlineEditSession.tileCoord.first,
            m_inlineEditSession.tileCoord.second);
        if (tile)
            tile->removeObject(objectId);
        m_document->removeTileIfEmpty(
            m_inlineEditSession.tileCoord.first,
            m_inlineEditSession.tileCoord.second);
    } else if (m_inlineEditSession.pageIndex >= 0) {
        Page* page = m_document->page(
            m_inlineEditSession.pageIndex);
        if (page)
            page->removeObject(objectId);
    }
    emit objectSelectionChanged();
    if (!dirty.isEmpty())
        update(dirty.toAlignedRect());
    else
        update();
}

void DocumentViewport::endInlineTextEdit(bool commit,
                                         bool targetBeingDeleted)
{
    if (!m_inlineEditSession.active)
        return;

    TextBoxObject* textBox = resolveInlineTextBox();
    if (!textBox) {
        if (m_inlineTextBoxEditor)
            m_inlineTextBoxEditor->hide();
        m_inlineEditSession.clear();
        const bool hadSelection = !m_selectedObjects.isEmpty();
        m_selectedObjects.clear();
        m_hoveredObject = nullptr;
        if (hadSelection)
            emit objectSelectionChanged();
        update();
        return;
    }

    const bool removeEmptyNew =
        m_inlineEditSession.newBox
        && textBox->text.trimmed().isEmpty();
    if (targetBeingDeleted && m_inlineEditSession.newBox) {
        removeUncommittedInlineTextBox();
    } else if (targetBeingDeleted) {
        // The delete action snapshots the current accepted object state.
    } else if (!commit) {
        textBox->applyState(m_inlineEditSession.startState);
        if (m_inlineEditSession.newBox)
            removeUncommittedInlineTextBox();
    } else if (removeEmptyNew) {
        removeUncommittedInlineTextBox();
    } else {
        const Document::TileCoord oldTile =
            m_inlineEditSession.tileCoord;
        Document::TileCoord newTile = oldTile;
        if (m_document->isEdgeless()) {
            relocateObjectsToCorrectTiles();
            for (const auto& coord :
                 m_document->allLoadedTileCoords()) {
                Page* tile =
                    m_document->getTile(coord.first, coord.second);
                if (tile && tile->objectById(textBox->id)) {
                    newTile = coord;
                    break;
                }
            }
        }

        if (m_inlineEditSession.newBox) {
            m_inlineEditSession.tileCoord = newTile;
            pushObjectInsertUndo(
                textBox, m_inlineEditSession.pageIndex,
                m_inlineEditSession.tileCoord);
            markInlineTextEditCommitted();
        } else if (!textBoxStatesEqual(
                       m_inlineEditSession.startState,
                       textBox->captureState())) {
            pushObjectTextEditUndo(
                textBox, m_inlineEditSession.startState,
                textBox->captureState(),
                m_inlineEditSession.pageIndex,
                oldTile, newTile);
            m_inlineEditSession.tileCoord = newTile;
            markInlineTextEditCommitted();
        }
    }

    if (m_inlineTextBoxEditor)
        m_inlineTextBoxEditor->hide();
    m_inlineEditSession.clear();
    update();
}

void DocumentViewport::commitInlineTextEdit()
{
    closeTextBoxFormatPopups(true);
    finishTextBoxFormatInteraction(true);
    endInlineTextEdit(true);
    syncTextBoxFormatBar();
}

void DocumentViewport::cancelInlineTextEdit()
{
    closeTextBoxFormatPopups(false);
    finishTextBoxFormatInteraction(false);
    endInlineTextEdit(false);
    syncTextBoxFormatBar();
}

QRectF DocumentViewport::proposedTextBoxCreationRect(
    const QPointF& startPoint, const QPointF& currentPoint,
    int pageIndex) const
{
    const qreal horizontalDistance =
        qAbs(currentPoint.x() - startPoint.x());
    const bool clickCreation =
        horizontalDistance < TextBoxObject::MINIMUM_WIDTH;
    qreal width = clickCreation
        ? TextBoxObject::DEFAULT_CREATION_WIDTH
        : qMax(TextBoxObject::MINIMUM_WIDTH, horizontalDistance);

    if (m_document && !m_document->isEdgeless() && pageIndex >= 0) {
        const QSizeF pageSize = m_document->pageSizeAt(pageIndex);
        if (pageSize.width() > 0.0)
            width = qMin(width, pageSize.width());
    }
    width = qMax<qreal>(1.0, width);

    TextBoxObject probe;
    probe.textLayoutVersion = TextBoxObject::CURRENT_TEXT_LAYOUT_VERSION;
    probe.fontSize = TextBoxObject::DEFAULT_BASE_FONT_SIZE;
    probe.fontColor = m_penColor;
    probe.text.clear();
    probe.size = QSizeF(width, 1.0);
    probe.reflowToWidth(width);

    const qreal left = clickCreation
        ? startPoint.x() - width / 2.0
        : qMin(startPoint.x(), currentPoint.x());
    QPointF topLeft(left, startPoint.y() - probe.size.height() / 2.0);

    if (m_document && !m_document->isEdgeless() && pageIndex >= 0) {
        topLeft = ObjectConstraints::clampPosition(
            topLeft, probe.size, m_document->pageSizeAt(pageIndex));
    }
    return QRectF(topLeft, probe.size);
}

QRectF DocumentViewport::proposedTextBoxCreationRectInViewport() const
{
    if (!m_document || !m_isCreatingTextBox)
        return QRectF();

    QPointF currentPoint;
    if (m_document->isEdgeless()) {
        currentPoint = viewportToDocument(m_lastPointerPos);
        const QRectF documentRect = proposedTextBoxCreationRect(
            m_textBoxCreateStartDoc, currentPoint, -1);
        return QRectF(documentToViewport(documentRect.topLeft()),
                      documentRect.size() * m_zoomLevel);
    }

    const PageHit hit = viewportToPage(m_lastPointerPos);
    currentPoint =
        hit.pageIndex == m_textBoxCreatePageIndex && hit.pageIndex >= 0
        ? hit.pagePoint
        : m_textBoxCreateStartDoc;
    const QRectF pageRect = proposedTextBoxCreationRect(
        m_textBoxCreateStartDoc, currentPoint, m_textBoxCreatePageIndex);
    const QPointF documentTopLeft =
        pagePosition(m_textBoxCreatePageIndex) + pageRect.topLeft();
    return QRectF(documentToViewport(documentTopLeft),
                  pageRect.size() * m_zoomLevel);
}

bool DocumentViewport::textBoxGeometryProposalAllowed(
    const TextBoxState& oldState, const TextBoxState& proposedState,
    int pageIndex) const
{
    if (!m_document || m_document->isEdgeless() || pageIndex < 0)
        return true;

    const QSizeF pageSize = m_document->pageSizeAt(pageIndex);
    auto overflow = [&pageSize](const TextBoxState& state) {
        const QRectF rect(state.position, state.size);
        return QVector<qreal>{
            qMax<qreal>(0.0, -rect.left()),
            qMax<qreal>(0.0, -rect.top()),
            qMax<qreal>(0.0, rect.right() - pageSize.width()),
            qMax<qreal>(0.0, rect.bottom() - pageSize.height())
        };
    };

    const QVector<qreal> oldOverflow = overflow(oldState);
    const QVector<qreal> proposedOverflow = overflow(proposedState);
    for (int i = 0; i < proposedOverflow.size(); ++i) {
        if (proposedOverflow[i] > oldOverflow[i] + 0.01)
            return false;
    }
    return true;
}

void DocumentViewport::showObjectGeometryFeedback(
    const QString& message, const QRectF& anchorViewportRect)
{
    m_objectGeometryFeedbackText = message;
    m_objectGeometryFeedbackAnchor = anchorViewportRect;
    if (m_objectGeometryFeedbackTimer)
        m_objectGeometryFeedbackTimer->start();
    update(anchorViewportRect.adjusted(-16.0, -16.0, 260.0, 80.0)
               .toAlignedRect());
}

QColor DocumentViewport::textBackdropForPage(const Page* page) const
{
    // PDF paper is whatever the renderer makes of it, not what the page color
    // says, so the inversion setting decides for those pages.
    if (page && page->backgroundType == Page::BackgroundType::PDF)
        return TextBoxObject::defaultBackgroundColor(
            m_isDarkMode && m_pdfDarkModeEnabled);

    QColor paper;
    if (page)
        paper = page->backgroundColor;
    else if (m_document)
        paper = m_document->defaultBackgroundColor;

    const bool darkPaper = paper.isValid() && paper.alpha() > 0
        ? paper.lightness() < 128
        : m_isDarkMode;
    return TextBoxObject::defaultBackgroundColor(darkPaper);
}

QColor DocumentViewport::paperColorForPage(const Page* page) const
{
    if (!page) return m_backgroundColor;

    if (page->backgroundType == Page::BackgroundType::PDF) {
        // MuPdfProvider clears every page to white before drawing it, so the
        // PDF's paper is white no matter what page->backgroundColor holds -
        // applyBackgroundSettings() used to stamp the notebook paper onto PDF
        // pages too, and saved bundles still carry that. Run the same transform
        // the raster gets so the fill and the page that lands on it agree.
        return (m_isDarkMode && m_pdfDarkModeEnabled)
            ? DarkModeUtils::invertColorLightness(QColor(Qt::white))
            : QColor(Qt::white);
    }

    return page->backgroundColor;
}

void DocumentViewport::createTextBoxAtRect(int pageIndex, const QRectF& rect, const QPointF& viewportPos,
                                           const QString& initialText)
{
    if (!m_document) return;
    Q_UNUSED(viewportPos);

    const TextBoxObject::DefaultTextStyle style = TextBoxObject::loadDefaultStyle();
    auto applySavedBackground = [&style](TextBoxObject* obj, const QColor& pageBackdrop) {
        QColor background = style.backgroundColor.isValid()
            ? style.backgroundColor : pageBackdrop;
        background.setAlpha(style.backgroundOpacity);
        obj->backgroundColor = background;
    };

    auto textObj = std::make_unique<TextBoxObject>();
    textObj->position = rect.topLeft();
    textObj->size = QSizeF(qMax<qreal>(1.0, rect.width()), 1.0);
    textObj->text = initialText;
    textObj->fontSize = style.fontSize;
    if (!style.fontFamily.isEmpty()) {
        textObj->fontFamily = style.fontFamily;
    }
    textObj->textLayoutVersion =
        TextBoxObject::CURRENT_TEXT_LAYOUT_VERSION;
    textObj->showBorder = style.showBorder;
    textObj->visible = true;
    textObj->fontColor = style.fontColor.isValid() ? style.fontColor : m_penColor;
    // reflowToWidth() derives the box height from the (pasted) text content.
    textObj->reflowToWidth(textObj->size.width());

    TextBoxObject* rawPtr = textObj.get();

    if (m_document->isEdgeless()) {
        auto coord = m_document->tileCoordForPoint(rect.topLeft());

        Page* targetTile = m_document->getOrCreateTile(coord.first, coord.second);
        if (!targetTile) {
            qWarning() << "createTextBoxAtRect: Failed to get/create tile";
            return;
        }

        QPointF tileOrigin(coord.first * Document::EDGELESS_TILE_SIZE,
                           coord.second * Document::EDGELESS_TILE_SIZE);
        textObj->position = rect.topLeft() - tileOrigin;
        applySavedBackground(textObj.get(), textBackdropForPage(targetTile));

        int activeLayer = m_edgelessActiveLayerIndex;
        int defaultAffinity = activeLayer - 1;
        textObj->setLayerAffinity(defaultAffinity);
        textObj->zOrder = getNextZOrderForAffinity(targetTile, defaultAffinity);

        targetTile->addObject(std::move(textObj));
    } else {
        Page* page = m_document->page(pageIndex);
        if (!page) {
            qWarning() << "createTextBoxAtRect: No page at index" << pageIndex;
            return;
        }
        applySavedBackground(textObj.get(), textBackdropForPage(page));

        int activeLayer = page->activeLayerIndex;
        int defaultAffinity = activeLayer - 1;
        textObj->setLayerAffinity(defaultAffinity);
        textObj->zOrder = getNextZOrderForAffinity(page, defaultAffinity);

        const qreal pageWidth = qMax<qreal>(1.0, page->size.width());
        if (textObj->size.width() > pageWidth)
            textObj->reflowToWidth(pageWidth);
        textObj->position = clampObjectPositionToPage(
            pageIndex, textObj->position, textObj->size);

        page->addObject(std::move(textObj));
    }

    deselectAllObjects();
    selectObject(rawPtr, false);

    update();
    startInlineTextEdit(rawPtr, true);
}

// ===== Link Slot Activation (Phase C.4.3) =====

void DocumentViewport::activateLinkSlot(int slotIndex)
{
    if (slotIndex < 0 || slotIndex >= LinkObject::SLOT_COUNT) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "activateLinkSlot: Invalid slot index" << slotIndex;
        #endif
        return;
    }
    
    // Must have exactly one LinkObject selected
    if (m_selectedObjects.size() != 1) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "activateLinkSlot: Need exactly one object selected";
        #endif
        return;
    }
    
    LinkObject* link = dynamic_cast<LinkObject*>(m_selectedObjects[0]);
    if (!link) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "activateLinkSlot: Selected object is not a LinkObject";
        #endif
        return;
    }
    
    const LinkSlot& slot = link->linkSlots[slotIndex];
    
    if (slot.isEmpty()) {
        // Empty slot - show menu to add link (Phase C.5.3)
        addLinkToSlot(slotIndex);
        return;
    }
    
    // Activate the slot based on type
    switch (slot.type) {
        case LinkSlot::Type::Position:
            followPositionLink(link, slotIndex);
            break;
            
        case LinkSlot::Type::Url:
#ifdef SPEEDYNOTE_DEBUG
            qDebug() << "activateLinkSlot: Opening URL" << slot.url;
#endif
            QDesktopServices::openUrl(QUrl(slot.url));
            break;
            
        case LinkSlot::Type::Markdown:
        {
            // Phase M.2: Open markdown note in sidebar
            QString noteId = slot.markdownNoteId;
            QString notePath = m_document->notesPath() + "/" + noteId + ".md";
            
            if (!QFile::exists(notePath)) {
                qWarning() << "activateLinkSlot: Markdown note file not found, clearing broken reference:" << notePath;
                link->linkSlots[slotIndex].clear();

                // Mark page/tile dirty and refresh the outline cache so the
                // right sidebar drops the now-broken slot reference.
                markLinkContainerDirtyAndRefreshOutline(link);

                emit documentModified();
                emit linkObjectListMayHaveChanged();   // M.7.3: refresh the right sidebar
                emit linkSlotsChanged();
                update();
                // TODO: Notify user that note was missing
                return;
            }
            
            #ifdef SPEEDYNOTE_DEBUG
            qDebug() << "activateLinkSlot: Opening markdown note" << noteId;
            #endif
            emit requestOpenMarkdownNote(noteId, link->id);
            break;
        }
            
        default:
            break;
    }
}

void DocumentViewport::addLinkToSlot(int slotIndex)
{
    // Phase C.5.3 (TEMPORARY): Simple menu UI for adding links to slots
    // This will be replaced with a proper subtoolbar in the future
    
    if (m_selectedObjects.size() != 1) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "addLinkToSlot: Need exactly one object selected";
        #endif
        return;
    }
    
    LinkObject* link = dynamic_cast<LinkObject*>(m_selectedObjects[0]);
    if (!link) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "addLinkToSlot: Selected object is not a LinkObject";
        #endif
        return;
    }
    
    if (slotIndex < 0 || slotIndex >= LinkObject::SLOT_COUNT) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "addLinkToSlot: Invalid slot index" << slotIndex;
        #endif
        return;
    }
    
    // Simple context menu (TEMPORARY UI)
    QMenu menu(this);
    ThemeColors::styleMenu(&menu, m_isDarkMode);

    // The position entry depends on whether a link is already half-made, and on
    // whether this is the annotation it was started from. Only one of start /
    // finish is ever offered, so there is no way to link an object to itself.
    const bool pairing = m_positionPairing.active;
    const bool isOrigin = isPairingOrigin(link);

    QAction* startAction = nullptr;
    QAction* finishAction = nullptr;
    QAction* cancelPairAction = nullptr;

    if (!pairing) {
        startAction = menu.addAction(tr("Start position link"));
    } else {
        if (!isOrigin) {
            const QString from = m_positionPairing.originDescription.trimmed();
            finishAction = menu.addAction(
                from.isEmpty()
                    ? tr("Finish position link here")
                    : tr("Finish position link from \"%1\"")
                          .arg(from.left(40)));
        }
        cancelPairAction = menu.addAction(tr("Cancel position link"));
    }

    QAction* urlAction = menu.addAction(tr("Add URL Link"));
    QAction* mdAction = menu.addAction(tr("Add Markdown Note"));
    
    QAction* selected = execMenuAt(menu, QCursor::pos());
    
    if (selected && selected == startAction) {
        beginPositionLinkPairing(link, slotIndex);
    } else if (selected && selected == finishAction) {
        completePositionLinkPairing(link, slotIndex);
    } else if (selected && selected == cancelPairAction) {
        cancelPositionLinkPairing();
    } else if (selected == urlAction) {
        QString url = QInputDialog::getText(this, tr("Add URL"), tr("Enter URL:"));
        if (!url.isEmpty()) {
            link->linkSlots[slotIndex].type = LinkSlot::Type::Url;
            link->linkSlots[slotIndex].url = url;
            
            // Marks the container dirty and refreshes the outline cache, so
            // filling the first slot on a highlight makes its scroll-bar
            // marker appear rather than waiting for a reload.
            markLinkContainerDirtyAndRefreshOutline(link);
            
            emit documentModified();
            emit linkSlotsChanged();
            update();
            
            #ifdef SPEEDYNOTE_DEBUG
            qDebug() << "addLinkToSlot: Added URL link to slot" << slotIndex << ":" << url;
            #endif
        }
    } else if (selected == mdAction) {
        // Phase M.2: Create markdown note for this slot
        createMarkdownNoteForSlot(slotIndex);
    }
}

// ============================================================================
// Position link navigation
// ============================================================================

void DocumentViewport::followPositionLink(LinkObject* source, int slotIndex)
{
    if (!source || !m_document) return;
    if (slotIndex < 0 || slotIndex >= LinkObject::SLOT_COUNT) return;

    // Copied out before navigating: bringing the destination into view can
    // evict the source's page, which would leave `source` dangling. The
    // container is recorded for the same reason, so the repair below can find
    // its way back without assuming the source is still on the current page.
    const LinkSlot slot = source->linkSlots[slotIndex];
    const QString sourceId = source->id;
    int sourcePageIndex = -1;
    Document::TileCoord sourceTile{};
    locateObjectContainer(sourceId, sourcePageIndex, sourceTile);

    if (slot.isEdgelessTarget) {
        // Save current position before jumping (Phase 4)
        pushPositionHistory();
        navigateToEdgelessPosition(slot.edgelessTileX, slot.edgelessTileY,
                                   slot.targetPosition);
    } else {
        navigateToPosition(slot.targetPageUuid, slot.targetPosition);
    }

    // A bare coordinate, which is every link written before pairing existed and
    // every back-link made by copying an annotation. Nothing to correct against.
    if (slot.targetObjectId.isEmpty()) return;

    Page* targetContainer = nullptr;
    Document::TileCoord targetTile{};
    int targetPageIndex = -1;
    if (slot.isEdgelessTarget) {
        targetTile = {slot.edgelessTileX, slot.edgelessTileY};
        targetContainer = m_document->getTile(targetTile.first, targetTile.second);
        targetPageIndex = 0;
    } else {
        targetPageIndex = m_document->pageIndexByUuid(slot.targetPageUuid);
        if (targetPageIndex >= 0) targetContainer = m_document->page(targetPageIndex);
    }
    if (!targetContainer) return;

    auto* target =
        dynamic_cast<LinkObject*>(targetContainer->objectById(slot.targetObjectId));
    if (!target) return;  // Deleted, or moved off this container.

    // Where the target is now, in the space the slot stores.
    QPointF centre = target->position + QPointF(target->size.width() / 2.0,
                                                target->size.height() / 2.0);
    if (slot.isEdgelessTarget) {
        centre += QPointF(targetTile.first * Document::EDGELESS_TILE_SIZE,
                          targetTile.second * Document::EDGELESS_TILE_SIZE);
    }

    if (QLineF(centre, slot.targetPosition).length() > POSITION_LINK_DRIFT_SLOP) {
        // Re-aim, then repair the slot so the drift is not re-measured on every
        // future jump. Writing during activation follows the markdown branch
        // above, which likewise clears a broken reference as it is followed.
        if (slot.isEdgelessTarget) {
            navigateToEdgelessPosition(targetTile.first, targetTile.second, centre);
        } else {
            navigateToPosition(slot.targetPageUuid, centre);
        }

        Page* sourceContainer =
            m_document->isEdgeless()
                ? m_document->getTile(sourceTile.first, sourceTile.second)
                : (sourcePageIndex >= 0 ? m_document->page(sourcePageIndex) : nullptr);
        auto* freshSource = sourceContainer
            ? dynamic_cast<LinkObject*>(sourceContainer->objectById(sourceId))
            : nullptr;
        if (freshSource) {
            freshSource->linkSlots[slotIndex].targetPosition = centre;
            markLinkContainerDirty(sourcePageIndex, sourceTile);
            emit documentModified();
        }
    }

    // Selecting the destination surfaces its bar with the return slot on it, so
    // the pairing is visible and the way back is one click.
    selectObject(target, false);
}

// ============================================================================
// Position link pairing
// ============================================================================

bool DocumentViewport::isPairingOrigin(const LinkObject* link, int* slotIndex) const
{
    if (!m_positionPairing.active || !link) return false;
    if (link->id != m_positionPairing.originObjectId) return false;
    if (slotIndex) *slotIndex = m_positionPairing.originSlotIndex;
    return true;
}

void DocumentViewport::beginPositionLinkPairing(LinkObject* origin, int slotIndex)
{
    if (!origin || !m_document) return;
    if (slotIndex < 0 || slotIndex >= LinkObject::SLOT_COUNT) return;
    if (!origin->linkSlots[slotIndex].isEmpty()) return;

    int pageIndex = -1;
    Document::TileCoord tileCoord{};
    Page* container = locateObjectContainer(origin->id, pageIndex, tileCoord);
    if (!container) {
        // With nowhere recorded to come back to, arming would strand the link.
        emit userWarning(tr("Cannot start a position link from this annotation."));
        return;
    }

    m_positionPairing.clear();
    m_positionPairing.originObjectId = origin->id;
    m_positionPairing.originSlotIndex = slotIndex;
    m_positionPairing.originIsEdgeless = m_document->isEdgeless();
    if (!m_positionPairing.originIsEdgeless) {
        m_positionPairing.originPageUuid = container->uuid;
    }
    m_positionPairing.originTileCoord = tileCoord;
    m_positionPairing.originDescription = origin->description;
    m_positionPairing.active = true;

    // Repaints the armed slot in its accent colour, which is the only standing
    // sign that a link is half-made.
    syncLinkObjectBar();
    update();
}

void DocumentViewport::cancelPositionLinkPairing()
{
    if (!m_positionPairing.active) return;

    m_positionPairing.clear();
    syncLinkObjectBar();
    update();
}

LinkObject* DocumentViewport::resolvePairingOrigin(int* pageIndex,
                                                  Document::TileCoord* tileCoord)
{
    if (!m_positionPairing.active || !m_document) return nullptr;

    Page* container = nullptr;
    if (m_positionPairing.originIsEdgeless) {
        container = m_document->getTile(m_positionPairing.originTileCoord.first,
                                       m_positionPairing.originTileCoord.second);
        if (pageIndex) *pageIndex = 0;
        if (tileCoord) *tileCoord = m_positionPairing.originTileCoord;
    } else {
        const int idx =
            m_document->pageIndexByUuid(m_positionPairing.originPageUuid);
        if (idx < 0) return nullptr;
        // Lazily reloads the page: the user had to navigate away to find the
        // other end, which normally evicted it.
        container = m_document->page(idx);
        if (pageIndex) *pageIndex = idx;
        if (tileCoord) *tileCoord = {0, 0};
    }
    if (!container) return nullptr;

    return dynamic_cast<LinkObject*>(
        container->objectById(m_positionPairing.originObjectId));
}

void DocumentViewport::setPositionTarget(LinkSlot& slot, const LinkObject* target,
                                         int targetSlotIndex,
                                         const QString& pageUuid,
                                         Document::TileCoord tileCoord) const
{
    if (!target) return;

    slot.type = LinkSlot::Type::Position;
    slot.targetObjectId = target->id;
    slot.targetSlotIndex = targetSlotIndex;

    const QPointF centre =
        target->position + QPointF(target->size.width() / 2.0,
                                   target->size.height() / 2.0);

    if (m_document && m_document->isEdgeless()) {
        slot.isEdgelessTarget = true;
        slot.edgelessTileX = tileCoord.first;
        slot.edgelessTileY = tileCoord.second;
        // Object positions are tile-local but edgeless navigation takes
        // document space, so the tile origin has to be folded in.
        slot.targetPosition =
            centre + QPointF(tileCoord.first * Document::EDGELESS_TILE_SIZE,
                             tileCoord.second * Document::EDGELESS_TILE_SIZE);
    } else {
        slot.isEdgelessTarget = false;
        slot.targetPageUuid = pageUuid;
        slot.targetPosition = centre;
    }
}

LinkObject* DocumentViewport::resolvePositionLinkPartner(
    const LinkObject* source, int slotIndex, int* partnerSlotIndex,
    int* partnerPageIndex, Document::TileCoord* partnerTile)
{
    if (!source || !m_document) return nullptr;
    if (slotIndex < 0 || slotIndex >= LinkObject::SLOT_COUNT) return nullptr;

    const LinkSlot& slot = source->linkSlots[slotIndex];
    if (slot.type != LinkSlot::Type::Position) return nullptr;
    if (slot.targetObjectId.isEmpty()) return nullptr;
    if (slot.targetSlotIndex < 0 || slot.targetSlotIndex >= LinkObject::SLOT_COUNT)
        return nullptr;

    // The slot records where its target lives, so the partner is reachable even
    // when its page is not currently loaded.
    Page* container = nullptr;
    int pageIndex = -1;
    Document::TileCoord tileCoord{};
    if (slot.isEdgelessTarget) {
        tileCoord = {slot.edgelessTileX, slot.edgelessTileY};
        container = m_document->getTile(tileCoord.first, tileCoord.second);
        pageIndex = 0;
    } else {
        pageIndex = m_document->pageIndexByUuid(slot.targetPageUuid);
        if (pageIndex >= 0) container = m_document->page(pageIndex);
    }
    if (!container) return nullptr;

    auto* partner =
        dynamic_cast<LinkObject*>(container->objectById(slot.targetObjectId));
    if (!partner) return nullptr;

    // The agreement has to hold in the other direction too. Without this a slot
    // the user re-pointed by hand, or a stale half left by an earlier teardown,
    // would be cleared as though it were still part of this pair.
    const LinkSlot& back = partner->linkSlots[slot.targetSlotIndex];
    if (back.type != LinkSlot::Type::Position
        || back.targetObjectId != source->id
        || back.targetSlotIndex != slotIndex) {
        return nullptr;
    }

    if (partnerSlotIndex) *partnerSlotIndex = slot.targetSlotIndex;
    if (partnerPageIndex) *partnerPageIndex = pageIndex;
    if (partnerTile) *partnerTile = tileCoord;
    return partner;
}

void DocumentViewport::completePositionLinkPairing(LinkObject* target,
                                                   int targetSlotIndex)
{
    if (!m_positionPairing.active || !target || !m_document) return;
    if (targetSlotIndex < 0 || targetSlotIndex >= LinkObject::SLOT_COUNT) return;

    // A link from an object to itself would navigate nowhere. The menu never
    // offers it; this guards the programmatic path.
    if (target->id == m_positionPairing.originObjectId) return;

    int originPageIndex = -1;
    Document::TileCoord originTile{};
    LinkObject* origin = resolvePairingOrigin(&originPageIndex, &originTile);
    if (!origin) {
        emit userWarning(tr("The other end of this link no longer exists."));
        cancelPositionLinkPairing();
        return;
    }

    const int originSlotIndex = m_positionPairing.originSlotIndex;
    if (originSlotIndex < 0 || originSlotIndex >= LinkObject::SLOT_COUNT
        || !origin->linkSlots[originSlotIndex].isEmpty()
        || !target->linkSlots[targetSlotIndex].isEmpty()) {
        emit userWarning(tr("That link slot is no longer free."));
        cancelPositionLinkPairing();
        return;
    }

    int targetPageIndex = -1;
    Document::TileCoord targetTile{};
    Page* targetContainer =
        locateObjectContainer(target->id, targetPageIndex, targetTile);
    if (!targetContainer) {
        emit userWarning(tr("Cannot finish the position link here."));
        return;
    }

    // Each end names the other by object and by slot, so either one navigates
    // to its partner and either one can release the pair.
    setPositionTarget(origin->linkSlots[originSlotIndex], target, targetSlotIndex,
                      targetContainer->uuid, targetTile);
    setPositionTarget(target->linkSlots[targetSlotIndex], origin, originSlotIndex,
                      m_positionPairing.originPageUuid,
                      m_positionPairing.originTileCoord);

    // Two objects that can sit on two different pages, so both containers have
    // to be marked; the pointer-based helper would resolve both to the current
    // page and quietly lose the origin's edit.
    markLinkContainerDirty(originPageIndex, originTile);
    markLinkContainerDirty(targetPageIndex, targetTile);

    m_positionPairing.clear();

    emit documentModified();
    emit linkObjectListMayHaveChanged();
    emit linkSlotsChanged();
    update();
}

void DocumentViewport::clearLinkSlot(int slotIndex)
{
    // Phase D: Clear a LinkObject slot content (called from LinkObjectBar)
    
    if (m_selectedObjects.size() != 1) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "clearLinkSlot: Need exactly one object selected";
        #endif
        return;
    }
    
    LinkObject* link = dynamic_cast<LinkObject*>(m_selectedObjects[0]);
    if (!link) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "clearLinkSlot: Selected object is not a LinkObject";
        #endif
        return;
    }
    
    if (slotIndex < 0 || slotIndex >= LinkObject::SLOT_COUNT) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "clearLinkSlot: Invalid slot index" << slotIndex;
        #endif
        return;
    }
    
    // Check if slot is already empty
    if (link->linkSlots[slotIndex].isEmpty()) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "clearLinkSlot: Slot" << slotIndex << "is already empty";
        #endif
        return;
    }
    
    LinkSlot& slot = link->linkSlots[slotIndex];
    LinkSlot::Type oldType = slot.type;

    // A pairing spends a slot at each end, so releasing one end releases the
    // other: leaving the far half behind would strand a slot on a page the user
    // is not looking at and may not remember. Resolved before the local clear,
    // since it reads this slot's target fields. Loading the partner's page
    // cannot evict this one -- Document::page() only ever loads on demand.
    int partnerSlotIndex = -1;
    int partnerPageIndex = -1;
    Document::TileCoord partnerTile{};
    LinkObject* partner = resolvePositionLinkPartner(
        link, slotIndex, &partnerSlotIndex, &partnerPageIndex, &partnerTile);

    // Phase M.2: If markdown slot, delete the note file
    if (slot.type == LinkSlot::Type::Markdown) {
        QString noteId = slot.markdownNoteId;
        if (!noteId.isEmpty()) {
            m_document->deleteNoteFile(noteId);
            #ifdef SPEEDYNOTE_DEBUG
            qDebug() << "clearLinkSlot: Deleted markdown note file" << noteId;
            #endif
        }
    }
    
    // Clear the slot using LinkSlot::clear() which resets to default state
    slot.clear();

    #ifdef SPEEDYNOTE_DEBUG
    qDebug() << "clearLinkSlot: Cleared slot" << slotIndex
             << "(was type" << static_cast<int>(oldType) << ")";
    #endif
    // Mark page/tile dirty and refresh the outline cache so the right
    // sidebar drops the cleared slot instead of rendering it as
    // "(missing note)" on its next lazy populate.
    markLinkContainerDirtyAndRefreshOutline(link);

    if (partner) {
        partner->linkSlots[partnerSlotIndex].clear();
        // The partner's own container, not the pointer-based helper: the two
        // ends can sit on different pages, and that helper would resolve this
        // one to the current page and lose the edit.
        markLinkContainerDirty(partnerPageIndex, partnerTile);

        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "clearLinkSlot: Also released partner slot"
                 << partnerSlotIndex << "on" << partner->id;
        #endif
    }

    emit documentModified();
    emit linkObjectListMayHaveChanged();   // M.7.3: refresh the right sidebar
    emit linkSlotsChanged();
    update();
}

void DocumentViewport::createMarkdownNoteForSlot(int slotIndex)
{
    // Phase M.2: Create a new markdown note for an empty LinkSlot
    
    // Validate selection - need exactly one LinkObject selected
    if (m_selectedObjects.size() != 1) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "createMarkdownNoteForSlot: Need exactly one object selected";
        #endif
        return;
    }
    
    LinkObject* link = dynamic_cast<LinkObject*>(m_selectedObjects[0]);
    if (!link) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "createMarkdownNoteForSlot: Selected object is not a LinkObject";
        #endif
        return;
    }
    
    // Validate slot index
    if (slotIndex < 0 || slotIndex >= LinkObject::SLOT_COUNT) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "createMarkdownNoteForSlot: Invalid slot index" << slotIndex;
        #endif
        return;
    }
    
    // Check slot is empty
    if (!link->linkSlots[slotIndex].isEmpty()) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "createMarkdownNoteForSlot: Slot" << slotIndex << "is not empty";
        #endif
        return;
    }
    
    // Check document is saved (needed for file path)
    QString notesDir = m_document->notesPath();
    if (notesDir.isEmpty()) {
        qWarning() << "createMarkdownNoteForSlot: Cannot create note - document not saved";
        emit userWarning(tr("Cannot create note: please save the document first."));
        return;
    }
    
    // Generate note ID
    QString noteId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    
    // Create note with default title from LinkObject description
    MarkdownNote note;
    note.id = noteId;
    note.title = link->description.isEmpty() 
        ? tr("Untitled Note") 
        : link->description.left(50);
    note.content = "";
    
    // Save note file
    QString filePath = notesDir + "/" + noteId + ".md";
    if (!note.saveToFile(filePath)) {
        qWarning() << "createMarkdownNoteForSlot: Failed to create note file:" << filePath;
        emit userWarning(tr("Failed to create note file. Check disk space and permissions."));
        return;
    }
    
    // Update slot
    link->linkSlots[slotIndex].type = LinkSlot::Type::Markdown;
    link->linkSlots[slotIndex].markdownNoteId = noteId;
    
    #ifdef SPEEDYNOTE_DEBUG
    qDebug() << "createMarkdownNoteForSlot: Created note" << noteId 
             << "for slot" << slotIndex << "title:" << note.title;
    #endif
    // Phase M.9: this link just gained a markdown slot, so its container's
    // outline contribution changed — mark the container dirty and refresh
    // the outline cache entry for that container before refreshNotesOutline
    // runs.
    markLinkContainerDirtyAndRefreshOutline(link);

    emit documentModified();
    // Emitted before requestOpenMarkdownNote so the slot buttons are already
    // correct if the sidebar handler spins a nested event loop.
    emit linkSlotsChanged();
    emit requestOpenMarkdownNote(noteId, link->id);
    
    update();
}

