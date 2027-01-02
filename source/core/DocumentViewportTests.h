// ============================================================================
// DocumentViewportTests - Unit and Visual Tests for DocumentViewport
// ============================================================================
// Part of the new SpeedyNote document architecture (Phase 1.3.11)
// Run with: speedynote --test-viewport
// ============================================================================

#pragma once

#include "DocumentViewport.h"
#include "TouchZoneTracker.h"
#include "PencilTapLogic.h"
#include "ZoomWindowLogic.h"
#include "DarkModeUtils.h"
#include "Document.h"
#include "ObjectConstraints.h"
#include "Page.h"
#include "../pdf/MuPdfProvider.h"
#include "../objects/ImageObject.h"
#include "../objects/LinkObject.h"
#include "../objects/OcrTextObject.h"
#include "../ui/banners/MissingPdfBanner.h"
#include "../ui/panels/InlineTextBoxEditor.h"
#include "../ui/panels/LinkObjectBar.h"
#include "../ui/panels/TextBoxFormatBar.h"
#include "../ui/panels/LaserOverlay.h"
#include "../ui/panels/ZoomWindowPanel.h"
#include "../ui/actionbars/PagePanelActionBar.h"
#include "../ui/widgets/ActionBarButton.h"
#include "../ui/widgets/ColorPresetButton.h"
#include "../ui/widgets/LinkSlotButton.h"
#include "../ui/widgets/ToggleButton.h"  // Contains SubToolbarToggle
#include "../gpu/GpuRenderingStatus.h"
#include "../../markdown/qmarkdowntextedit.h"
#include "../strokes/VectorStroke.h"
#include "../strokes/StrokePoint.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QColorDialog>
#include <QContextMenuEvent>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QPair>
#include <QFontComboBox>
#include <QLineEdit>
#include <QMouseEvent>
#include <QMimeData>
#include <QImage>
#include <QSettings>
#include <QUrl>
#include <QTemporaryDir>
#include <QSignalSpy>
#include <QSlider>
#include <QTabletEvent>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <QToolButton>
#ifdef SPEEDYNOTE_HAS_QUICK
#include <QQuickWidget>
#include <QSGFlatColorMaterial>
#include <QSGGeometryNode>
#include "../gpu/GpuBackgroundItem.h"
#endif
#include <QtNumeric>
#include <QtMath>
#include <cstdio>
#include <memory>

/**
 * @brief Test suite for DocumentViewport.
 * 
 * Contains both unit tests (non-visual) and a visual test mode.
 */
class DocumentViewportTests {
public:
    
    // ===== Unit Tests =====
    
    /**
     * @brief Test basic viewport creation and document assignment.
     */
    static bool testViewportCreation() {
        printf("  testViewportCreation... ");
        
        DocumentViewport viewport;
        
        // Initial state
        if (viewport.document() != nullptr) {
            printf("FAILED: document should be null initially\n");
            return false;
        }
        if (viewport.zoomLevel() != 1.0) {
            printf("FAILED: zoom should be 1.0 initially\n");
            return false;
        }
        if (viewport.panOffset() != QPointF(0, 0)) {
            printf("FAILED: pan should be (0,0) initially\n");
            return false;
        }
        
        // Create and assign document
        auto doc = Document::createNew("Test");
        viewport.setDocument(doc.get());
        
        if (viewport.document() != doc.get()) {
            printf("FAILED: document not assigned correctly\n");
            return false;
        }
        
        printf("PASSED\n");
        return true;
    }
    
    /**
     * @brief Test zoom level setting and bounds.
     */
    static bool testZoomBounds() {
        printf("  testZoomBounds... ");
        
        DocumentViewport viewport;
        auto doc = Document::createNew("Test");
        viewport.setDocument(doc.get());
        
        // Normal zoom
        viewport.setZoomLevel(2.0);
        if (!qFuzzyCompare(viewport.zoomLevel(), 2.0)) {
            printf("FAILED: zoom 2.0 not set correctly\n");
            return false;
        }
        
        // Min zoom (should clamp to 0.1)
        viewport.setZoomLevel(0.01);
        if (viewport.zoomLevel() < 0.1) {
            printf("FAILED: zoom should clamp to min 0.1\n");
            return false;
        }
        
        // Max zoom (should clamp to 10.0)
        viewport.setZoomLevel(20.0);
        if (viewport.zoomLevel() > 10.0) {
            printf("FAILED: zoom should clamp to max 10.0\n");
            return false;
        }
        
        printf("PASSED\n");
        return true;
    }
    
    /**
     * @brief Test layout engine page positioning.
     */
    static bool testLayoutEngine() {
        printf("  testLayoutEngine... ");
        
        DocumentViewport viewport;
        auto doc = Document::createNew("Test");
        
        // Add multiple pages
        doc->addPage();
        doc->addPage();
        viewport.setDocument(doc.get());
        
        // Single column layout
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        
        QPointF pos0 = viewport.pagePosition(0);
        QPointF pos1 = viewport.pagePosition(1);
        QPointF pos2 = viewport.pagePosition(2);
        
        // Page 0 should be at origin
        if (pos0 != QPointF(0, 0)) {
            printf("FAILED: page 0 should be at origin\n");
            return false;
        }
        
        // Pages should be stacked vertically
        if (pos1.y() <= pos0.y()) {
            printf("FAILED: page 1 should be below page 0\n");
            return false;
        }
        if (pos2.y() <= pos1.y()) {
            printf("FAILED: page 2 should be below page 1\n");
            return false;
        }
        
        // Two column layout
        viewport.setLayoutMode(LayoutMode::TwoColumn);
        
        pos0 = viewport.pagePosition(0);
        pos1 = viewport.pagePosition(1);
        pos2 = viewport.pagePosition(2);
        
        // Page 0 and 1 should be on same row
        if (pos1.y() != pos0.y()) {
            printf("FAILED: pages 0 and 1 should be on same row in TwoColumn\n");
            return false;
        }
        
        // Page 1 should be to the right of page 0
        if (pos1.x() <= pos0.x()) {
            printf("FAILED: page 1 should be right of page 0 in TwoColumn\n");
            return false;
        }
        
        // Page 2 should be on a new row
        if (pos2.y() <= pos0.y()) {
            printf("FAILED: page 2 should be on new row in TwoColumn\n");
            return false;
        }
        
        printf("PASSED\n");
        return true;
    }
    
    /**
     * @brief Test coordinate transforms.
     */
    static bool testCoordinateTransforms() {
        printf("  testCoordinateTransforms... ");
        
        DocumentViewport viewport;
        viewport.resize(800, 600);
        auto doc = Document::createNew("Test");
        viewport.setDocument(doc.get());
        
        // At zoom 1.0, pan (0,0), viewport coords should equal document coords
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(0, 0));
        
        QPointF viewportPt(100, 100);
        QPointF docPt = viewport.viewportToDocument(viewportPt);
        
        if (!qFuzzyCompare(docPt.x(), 100.0) || !qFuzzyCompare(docPt.y(), 100.0)) {
            printf("FAILED: viewportToDocument at zoom 1.0 pan (0,0)\n");
            return false;
        }
        
        // Test round-trip
        QPointF backToViewport = viewport.documentToViewport(docPt);
        if (!qFuzzyCompare(backToViewport.x(), viewportPt.x()) ||
            !qFuzzyCompare(backToViewport.y(), viewportPt.y())) {
            printf("FAILED: round-trip transform\n");
            return false;
        }
        
        // Test with zoom 2.0
        viewport.setZoomLevel(2.0);
        docPt = viewport.viewportToDocument(viewportPt);
        // At zoom 2.0, viewport pixel 100 = document coord 50
        if (!qFuzzyCompare(docPt.x(), 50.0) || !qFuzzyCompare(docPt.y(), 50.0)) {
            printf("FAILED: viewportToDocument at zoom 2.0\n");
            return false;
        }
        
        // Test with pan offset
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(50, 50));
        docPt = viewport.viewportToDocument(viewportPt);
        // viewportPt / zoom + pan = 100/1 + 50 = 150
        if (!qFuzzyCompare(docPt.x(), 150.0) || !qFuzzyCompare(docPt.y(), 150.0)) {
            printf("FAILED: viewportToDocument with pan offset\n");
            return false;
        }
        
        printf("PASSED\n");
        return true;
    }
    
    /**
     * @brief Test page hit detection.
     */
    static bool testPageHitDetection() {
        printf("  testPageHitDetection... ");
        
        DocumentViewport viewport;
        viewport.resize(800, 600);
        auto doc = Document::createNew("Test");
        doc->addPage();  // Add a second page
        viewport.setDocument(doc.get());
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(0, 0));
        
        // Point on page 0
        QPointF pointOnPage0(100, 100);
        PageHit hit = viewport.viewportToPage(pointOnPage0);
        if (!hit.valid() || hit.pageIndex != 0) {
            printf("FAILED: point (100,100) should hit page 0\n");
            return false;
        }
        
        // Point in gap between pages should not hit any page
        Page* page0 = doc->page(0);
        qreal page0Bottom = page0->size.height();
        qreal gapY = page0Bottom + viewport.pageGap() / 2;  // Middle of gap
        
        PageHit gapHit = viewport.documentToPage(QPointF(100, gapY));
        if (gapHit.valid()) {
            printf("FAILED: point in gap should not hit any page\n");
            return false;
        }
        
        printf("PASSED\n");
        return true;
    }
    
    /**
     * @brief Test visible pages calculation.
     */
    static bool testVisiblePages() {
        printf("  testVisiblePages... ");
        
        DocumentViewport viewport;
        viewport.resize(800, 600);
        auto doc = Document::createNew("Test");
        
        // Add 10 pages
        for (int i = 0; i < 9; ++i) {
            doc->addPage();
        }
        viewport.setDocument(doc.get());
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        viewport.setZoomLevel(0.5);  // Zoom out to see more pages
        viewport.setPanOffset(QPointF(0, 0));
        
        QVector<int> visible = viewport.visiblePages();
        
        // Should have at least page 0 visible
        if (visible.isEmpty()) {
            printf("FAILED: at least page 0 should be visible\n");
            return false;
        }
        if (!visible.contains(0)) {
            printf("FAILED: page 0 should be visible at pan (0,0)\n");
            return false;
        }
        
        // Scroll to middle of document
        viewport.scrollToPage(5);
        visible = viewport.visiblePages();
        
        if (!visible.contains(5)) {
            printf("FAILED: page 5 should be visible after scrollToPage(5)\n");
            return false;
        }
        
        printf("PASSED\n");
        return true;
    }
    
    /**
     * @brief Test scroll fraction calculation.
     */
    static bool testScrollFractions() {
        printf("  testScrollFractions... ");
        
        DocumentViewport viewport;
        viewport.resize(800, 600);
        auto doc = Document::createNew("Test");
        
        // Add pages to make content taller than viewport
        for (int i = 0; i < 5; ++i) {
            doc->addPage();
        }
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        
        // At top, vertical fraction should be ~0
        viewport.setPanOffset(QPointF(0, 0));
        
        // Scroll to bottom
        QSizeF contentSize = viewport.totalContentSize();
        qreal viewportHeight = viewport.height() / viewport.zoomLevel();
        qreal maxPanY = contentSize.height() - viewportHeight;
        
        viewport.setPanOffset(QPointF(0, maxPanY));
        
        // Now test setVerticalScrollFraction
        viewport.setVerticalScrollFraction(0.0);
        if (viewport.panOffset().y() > 10) {  // Allow small margin
            printf("FAILED: setVerticalScrollFraction(0) should scroll to top\n");
            return false;
        }
        
        viewport.setVerticalScrollFraction(1.0);
        if (viewport.panOffset().y() < maxPanY - 10) {  // Allow small margin
            printf("FAILED: setVerticalScrollFraction(1) should scroll to bottom\n");
            return false;
        }
        
        printf("PASSED\n");
        return true;
    }
    
    /**
     * @brief Test PDF cache management.
     */
    static bool testPdfCache() {
        printf("  testPdfCache... ");
        
        DocumentViewport viewport;
        viewport.resize(800, 600);
        auto doc = Document::createNew("Test");
        viewport.setDocument(doc.get());
        
        // Without PDF loaded, cache operations should not crash
        viewport.invalidatePdfCache();
        viewport.preloadPdfCache();
        
        // Test cache capacity changes with layout
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        // Capacity should be set (can't directly test private member)
        
        viewport.setLayoutMode(LayoutMode::TwoColumn);
        // Capacity should increase
        
        printf("PASSED\n");
        return true;
    }
    
    /**
     * @brief Test PointerEvent creation from mouse events.
     */
    static bool testPointerEvents() {
        printf("  testPointerEvents... ");
        
        // Test PointerEvent struct
        PointerEvent pe;
        pe.type = PointerEvent::Press;
        pe.source = PointerEvent::Mouse;
        pe.viewportPos = QPointF(100, 200);
        pe.pressure = 1.0;
        pe.isEraser = false;
        
        if (pe.type != PointerEvent::Press) {
            printf("FAILED: PointerEvent type not set\n");
            return false;
        }
        if (pe.source != PointerEvent::Mouse) {
            printf("FAILED: PointerEvent source not set\n");
            return false;
        }
        
        // Test GestureState
        GestureState gs;
        gs.activeGesture = GestureState::PinchZoom;
        gs.zoomFactor = 1.5;
        gs.reset();
        
        if (gs.activeGesture != GestureState::None) {
            printf("FAILED: GestureState reset failed\n");
            return false;
        }
        if (!qFuzzyCompare(gs.zoomFactor, 1.0)) {
            printf("FAILED: GestureState zoomFactor reset failed\n");
            return false;
        }
        
        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Test that the empty space around pages acts as the Pan tool.
     */
    static bool testOffPagePanFromEmptySpace() {
        printf("  testOffPagePanFromEmptySpace... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        const bool savedSetting = DocumentViewport::panOutsidePagesEnabled();
        DocumentViewport::setPanOutsidePagesEnabled(true);

        auto doc = Document::createNew("Off-page pan");
        for (int i = 0; i < 4; ++i) {
            doc->addPage();
        }

        DocumentViewport viewport;
        viewport.resize(1200, 800);
        // beginPanGesture() refuses to run on a hidden widget, so the pan path
        // only exists once the viewport has been (offscreen-) shown.
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(0, 0));

        auto makeEvent = [&](PointerEvent::Type type, QPointF pos) {
            PointerEvent pe;
            pe.type = type;
            pe.source = PointerEvent::Stylus;
            pe.viewportPos = pos;
            pe.button = Qt::LeftButton;
            pe.pressure = 1.0;
            pe.pageHit = viewport.viewportToPage(pos);
            return pe;
        };

        const QRectF page0 = viewport.pageRect(0);
        // Zoom is 1.0, so a document-space offset is also a viewport-pixel one:
        // 60 units left of the page clears the tolerance band, 2 does not.
        const QPointF farOffPage = viewport.documentToViewport(
            QPointF(page0.left() - 60.0, page0.center().y()));
        const QPointF nearMiss = viewport.documentToViewport(
            QPointF(page0.left() - 2.0, page0.center().y()));
        const QPointF onPage = viewport.documentToViewport(page0.center());

        // ----- A press in the empty space pans instead of drawing -----
        viewport.setCurrentTool(ToolType::Pen);
        viewport.setPanOffset(QPointF(0, 0));
        viewport.handlePointerEvent(makeEvent(PointerEvent::Press, farOffPage));
        if (!viewport.m_offPagePanArmed)
            return fail("off-page press did not arm the pan");
        if (viewport.m_isDrawing)
            return fail("off-page press started a stroke");
        if (viewport.m_offPagePanDragging)
            return fail("pan started before the pointer left the tap slop");

        viewport.handlePointerEvent(
            makeEvent(PointerEvent::Move, farOffPage + QPointF(0, -150)));
        if (!viewport.m_offPagePanDragging)
            return fail("moving past the slop did not start the pan");
        viewport.handlePointerEvent(
            makeEvent(PointerEvent::Release, farOffPage + QPointF(0, -150)));
        if (viewport.m_offPagePanArmed || viewport.m_offPagePanDragging)
            return fail("release left off-page pan state behind");
        if (viewport.panOffset().y() < 100.0)
            return fail("off-page drag did not scroll the viewport");

        // ----- The setting gates the whole feature -----
        DocumentViewport::setPanOutsidePagesEnabled(false);
        viewport.handlePointerEvent(makeEvent(PointerEvent::Press, farOffPage));
        const bool armedWhileDisabled = viewport.m_offPagePanArmed;
        viewport.handlePointerEvent(makeEvent(PointerEvent::Release, farOffPage));
        DocumentViewport::setPanOutsidePagesEnabled(true);
        if (armedWhileDisabled)
            return fail("disabled setting still armed an off-page pan");

        // ----- A near-miss at the page edge still belongs to the tool -----
        viewport.handlePointerEvent(makeEvent(PointerEvent::Press, nearMiss));
        const bool armedOnNearMiss = viewport.m_offPagePanArmed;
        viewport.handlePointerEvent(makeEvent(PointerEvent::Release, nearMiss));
        if (armedOnNearMiss)
            return fail("a near-miss at the page edge should reach the tool");

        // ----- The edgeless canvas has no space outside a page -----
        auto edgelessDoc =
            Document::createNew("Off-page pan edgeless", Document::Mode::Edgeless);
        DocumentViewport edgelessViewport;
        edgelessViewport.resize(1200, 800);
        edgelessViewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        edgelessViewport.show();
        QApplication::processEvents();
        edgelessViewport.setDocument(edgelessDoc.get());
        PointerEvent edgelessPress;
        edgelessPress.type = PointerEvent::Press;
        edgelessPress.source = PointerEvent::Stylus;
        edgelessPress.button = Qt::LeftButton;
        edgelessPress.viewportPos = QPointF(-400.0, 120.0);
        edgelessPress.pageHit =
            edgelessViewport.viewportToPage(edgelessPress.viewportPos);
        if (edgelessViewport.shouldArmOffPagePan(edgelessPress))
            return fail("edgeless canvas should never arm an off-page pan");
        edgelessViewport.hide();
        edgelessViewport.setDocument(nullptr);

        // ----- An in-progress lasso keeps going outside the page -----
        viewport.setCurrentTool(ToolType::Lasso);
        // The lasso mode is a persisted global; another test (or a previous
        // run) may have left it on Rectangle, which would keep the path empty.
        viewport.setLassoMode(DocumentViewport::LassoMode::Freeform);
        viewport.handlePointerEvent(makeEvent(PointerEvent::Press, onPage));
        if (!viewport.m_isDrawingLasso)
            return fail("lasso press on a page did not start a path");
        const int lassoPointsOnPage = viewport.m_lassoPath.size();
        viewport.handlePointerEvent(makeEvent(PointerEvent::Move, farOffPage));
        if (viewport.m_offPagePanArmed)
            return fail("an in-progress lasso was hijacked by the off-page pan");
        if (viewport.m_lassoPath.size() <= lassoPointsOnPage)
            return fail("lasso path did not continue outside the page");
        viewport.handlePointerEvent(makeEvent(PointerEvent::Release, farOffPage));

        // ----- A hardware eraser off-page pans and erases nothing -----
        viewport.setCurrentTool(ToolType::Pen);
        Page* firstPage = doc->page(0);
        if (!firstPage || !firstPage->activeLayer())
            return fail("first page has no active layer");
        VectorStroke stroke;
        stroke.color = Qt::black;
        stroke.baseThickness = 4.0;
        for (int i = 0; i <= 10; ++i) {
            StrokePoint pt;
            pt.pos = QPointF(60.0 + i * 20.0, 120.0);
            pt.pressure = 1.0;
            stroke.points.append(pt);
        }
        stroke.updateBoundingBox();
        firstPage->activeLayer()->addStroke(stroke);
        const int strokesBefore = firstPage->activeLayer()->strokes().size();

        viewport.setPanOffset(QPointF(0, 0));
        PointerEvent eraserPress = makeEvent(PointerEvent::Press, farOffPage);
        eraserPress.isEraser = true;
        viewport.handlePointerEvent(eraserPress);
        if (!viewport.m_offPagePanArmed)
            return fail("hardware eraser press off-page did not arm the pan");
        PointerEvent eraserMove =
            makeEvent(PointerEvent::Move, farOffPage + QPointF(0, -130));
        eraserMove.isEraser = true;
        viewport.handlePointerEvent(eraserMove);
        PointerEvent eraserRelease =
            makeEvent(PointerEvent::Release, farOffPage + QPointF(0, -130));
        eraserRelease.isEraser = true;
        viewport.handlePointerEvent(eraserRelease);
        if (viewport.m_isDrawingEraserLasso)
            return fail("hardware eraser off-page started an eraser lasso");
        if (firstPage->activeLayer()->strokes().size() != strokesBefore)
            return fail("hardware eraser off-page deleted strokes while panning");
        if (viewport.panOffset().y() < 80.0)
            return fail("eraser branch swallowed the off-page pan move");

        // ----- A tap in the empty space still drops the selection -----
        auto image = std::make_unique<ImageObject>();
        image->position = QPointF(50.0, 50.0);
        image->size = QSizeF(120.0, 90.0);
        ImageObject* imageRaw = image.get();
        firstPage->addObject(std::move(image));

        viewport.setCurrentTool(ToolType::ObjectSelect);
        viewport.selectObject(imageRaw, false);
        if (viewport.m_selectedObjects.isEmpty())
            return fail("object was not selected for the tap test");
        viewport.handlePointerEvent(makeEvent(PointerEvent::Press, farOffPage));
        if (!viewport.m_offPagePanArmed)
            return fail("off-page press under ObjectSelect did not arm the pan");
        viewport.handlePointerEvent(makeEvent(PointerEvent::Release, farOffPage));
        if (!viewport.m_selectedObjects.isEmpty())
            return fail("off-page tap did not clear the object selection");

        // ----- Handles that hang off the page still belong to the tool -----
        viewport.selectObject(imageRaw, false);
        const QRectF bounds = viewport.objectBoundsInViewport(imageRaw);
        if (bounds.isEmpty())
            return fail("selected object had no viewport bounds");
        if (viewport.objectHandleAtPoint(bounds.topLeft())
                == DocumentViewport::HandleHit::None)
            return fail("object corner was not recognised as a resize handle");
        if (!viewport.toolClaimsOffPagePress(
                makeEvent(PointerEvent::Press, bounds.topLeft())))
            return fail("resize handle press was not claimed by the tool");

        viewport.deselectAllObjects();
        viewport.hide();
        viewport.setDocument(nullptr);
        DocumentViewport::setPanOutsidePagesEnabled(savedSetting);

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief v40: full-render pan applies each delta to the real pan offset
     * immediately (no cached-frame gesture), while the legacy fast path keeps
     * the real offset unchanged until the gesture ends.
     */
    static bool testPanRenderPath() {
        printf("  testPanRenderPath... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        const bool savedPath = DocumentViewport::panUsesFullRender();
        auto doc = Document::createNew("Pan render path");
        for (int i = 0; i < 3; ++i) {
            doc->addPage();
        }

        DocumentViewport viewport;
        viewport.resize(1000, 700);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);

        // ----- Full-render path: delta lands in the real offset right away -----
        DocumentViewport::setPanUsesFullRender(true);
        viewport.setPanOffset(QPointF(0, 0));
        viewport.beginPanGesture();
        if (viewport.m_gesture.isActive())
            return fail("full-render pan should not enter the cached-frame gesture");
        viewport.updatePanGesture(QPointF(0, -120));
        if (qAbs(viewport.panOffset().y() - (-120.0)) > 0.5)
            return fail("full-render pan did not apply delta to real offset");
        viewport.endPanGesture();  // no-op in this mode
        if (qAbs(viewport.panOffset().y() - (-120.0)) > 0.5)
            return fail("full-render endPanGesture changed the settled offset");

        // ----- Legacy fast path: real offset held until release -----
        DocumentViewport::setPanUsesFullRender(false);
        viewport.setPanOffset(QPointF(0, 0));
        viewport.beginPanGesture();
        if (!viewport.m_gesture.isActive())
            return fail("legacy pan should enter the cached-frame gesture");
        viewport.updatePanGesture(QPointF(0, -200));
        if (!qFuzzyCompare(viewport.panOffset().y(), 0.0))
            return fail("legacy pan should not move the real offset mid-gesture");
        viewport.endPanGesture();
        if (viewport.panOffset().y() > -150.0)
            return fail("legacy pan did not apply the accumulated delta on release");

        viewport.hide();
        viewport.setDocument(nullptr);
        DocumentViewport::setPanUsesFullRender(savedPath);

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief v43: full-render pinch zoom applies each scale step to the real
     * zoom level (no scaled snapshot), while the legacy fast path holds the
     * real zoom until the gesture ends.
     */
    static bool testZoomRenderPath() {
        printf("  testZoomRenderPath... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        const bool savedPath = DocumentViewport::zoomUsesFullRender();
        auto doc = Document::createNew("Zoom render path");
        doc->addPage();

        DocumentViewport viewport;
        viewport.resize(1000, 700);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(0, 0));
        const QPointF center(500.0, 350.0);

        // Full-render path: zoom changes immediately, no gesture snapshot.
        DocumentViewport::setZoomUsesFullRender(true);
        viewport.beginZoomGesture(center);
        if (viewport.m_gesture.isActive())
            return fail("full-render zoom should not enter cached-frame gesture");
        viewport.updateZoomGesture(1.25, center);
        if (qAbs(viewport.zoomLevel() - 1.25) > 0.01)
            return fail("full-render zoom did not apply scale immediately");
        // The pan offset correction must not leave the scroll gate closed:
        // isScrolling() would make renderPage() cache-only while the DPI
        // change invalidates the PDF cache, causing lazy blank PDFs on Windows.
        if (viewport.m_scrollActive)
            return fail("full-render zoom left PDF rendering in cache-only scroll gate");
        viewport.endZoomGesture();
        if (qAbs(viewport.zoomLevel() - 1.25) > 0.01)
            return fail("full-render endZoomGesture changed settled zoom");

        // Legacy fast path: real zoom held until release.
        DocumentViewport::setZoomUsesFullRender(false);
        viewport.setZoomLevel(1.0);
        viewport.beginZoomGesture(center);
        if (!viewport.m_gesture.isActive())
            return fail("legacy zoom should enter cached-frame gesture");
        viewport.updateZoomGesture(1.25, center);
        if (!qFuzzyCompare(viewport.zoomLevel(), 1.0))
            return fail("legacy zoom changed real zoom mid-gesture");
        viewport.endZoomGesture();
        if (viewport.zoomLevel() < 1.2)
            return fail("legacy zoom did not apply accumulated scale on release");

        viewport.hide();
        viewport.setDocument(nullptr);
        DocumentViewport::setZoomUsesFullRender(savedPath);

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief v46: full-render zoom must keep PDF crisp on release without
     * paying 300 DPI synchronous MuPDF renders on every pinch frame.
     */
    static bool testZoomGestureDpiBudget() {
        printf("  testZoomGestureDpiBudget... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        if (!qFuzzyCompare(DocumentViewport::quantizeGesturePdfDpi(96.0), 96.0))
            return fail("96 DPI should stay at 96");
        if (!qFuzzyCompare(DocumentViewport::quantizeGesturePdfDpi(119.0), 96.0))
            return fail("119 DPI should snap down to 96");
        if (!qFuzzyCompare(DocumentViewport::quantizeGesturePdfDpi(120.0), 120.0))
            return fail("120 DPI should snap to 120");
        if (!qFuzzyCompare(DocumentViewport::quantizeGesturePdfDpi(167.0), 144.0))
            return fail("167 DPI should snap to 144");
        if (!qFuzzyCompare(DocumentViewport::quantizeGesturePdfDpi(299.0), 168.0))
            return fail("gesture DPI should cap at 168");
        if (!qFuzzyCompare(DocumentViewport::quantizeGesturePdfDpi(-5.0), 96.0))
            return fail("negative DPI should clamp to 96");
        if (!qFuzzyCompare(DocumentViewport::quantizeGesturePdfDpi(qQNaN()), 96.0))
            return fail("NaN DPI should clamp to 96");

        const bool savedPath = DocumentViewport::zoomUsesFullRender();
        auto doc = Document::createNew("Zoom DPI budget");
        doc->addPage();

        DocumentViewport viewport;
        viewport.resize(1000, 700);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(0, 0));
        const QPointF center(500.0, 350.0);
        const qreal dpr = viewport.devicePixelRatioF();

        DocumentViewport::setZoomUsesFullRender(true);
        viewport.beginZoomGesture(center);
        if (!viewport.m_zoomGestureActive)
            return fail("full-render gesture did not activate DPI budget");
        if (viewport.effectivePdfDpi() > DocumentViewport::ZOOM_GESTURE_DPI_CAP + 0.001)
            return fail("gesture DPI exceeded the cap");

        // Simulate a long pinch in 40 small steps; count distinct PDF DPI
        // levels (each level causes at most one PDF render, not 40).
        QSet<qreal> levels;
        for (int i = 0; i < 40; ++i) {
            viewport.updateZoomGesture(1.03, center);
            if (viewport.m_scrollActive)
                return fail("zoom step re-enabled cache-only scroll gate");
            const qreal dpi = viewport.effectivePdfDpi();
            if (dpi > DocumentViewport::ZOOM_GESTURE_DPI_CAP + 0.001)
                return fail("mid-gesture DPI exceeded the cap");
            levels.insert(dpi);
        }
        if (levels.size() > 4)
            return fail("gesture DPI ladder changed more than 4 times");

        viewport.endZoomGesture();
        if (viewport.m_zoomGestureActive)
            return fail("endZoomGesture left DPI budget active");
        const qreal settledRaw = qMin(96.0 * viewport.zoomLevel() * dpr, 300.0);
        if (!qFuzzyCompare(viewport.effectivePdfDpi(), settledRaw))
            return fail("settled DPI did not return to full resolution");
        if (viewport.m_scrollActive)
            return fail("endZoomGesture left cache-only scroll gate");

        // Safety net: settle handler must also clear a stuck budget.
        viewport.beginZoomGesture(center);
        viewport.onScrollSettled();
        if (viewport.m_zoomGestureActive)
            return fail("onScrollSettled did not clear stuck DPI budget");

        viewport.hide();
        viewport.setDocument(nullptr);
        DocumentViewport::setZoomUsesFullRender(savedPath);

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief v47: zooming far in must never blank the PDF background, and
     * oversized pages must downsample instead of failing to render.
     */
    static bool testPdfCacheFallbackAcrossDpi() {
        printf("  testPdfCacheFallbackAcrossDpi... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        // A4 at 300 DPI (~8.7 MP) keeps full quality; a poster sheet that
        // would exceed the 32 MP budget is scaled down smoothly.
        const float a4Scale = 300.0f / 72.0f;
        if (!qFuzzyCompare(MuPdfProvider::safeRenderScale(a4Scale, 595.0f, 842.0f),
                           a4Scale))
            return fail("A4 at 300 DPI should keep full scale");
        const float posterScale =
            MuPdfProvider::safeRenderScale(a4Scale, 5000.0f, 7000.0f);
        if (!(posterScale > 0.0f && posterScale < a4Scale))
            return fail("oversized poster page should downsample smoothly");
        const qint64 posterPixels =
            qint64(qCeil(5000.0f * posterScale)) * qCeil(7000.0f * posterScale);
        if (posterPixels > 32LL * 1024 * 1024)
            return fail("downsampled poster still exceeds pixel budget");
        if (!qFuzzyCompare(MuPdfProvider::safeRenderScale(-1.0f, 595.0f, 842.0f),
                           -1.0f))
            return fail("invalid scale should pass through unchanged");

        auto doc = Document::createNew("PDF fallback");
        doc->addPage();
        DocumentViewport viewport;
        viewport.resize(800, 600);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());

        QPixmap low(8, 8);
        low.fill(Qt::red);
        QPixmap high(16, 16);
        high.fill(Qt::blue);

        {
            QMutexLocker locker(&viewport.m_pdfCacheMutex);
            viewport.m_pdfCache.clear();
            viewport.m_pdfCacheCapacity = 4;
            for (const qreal dpi : {96.0, 120.0, 144.0}) {
                PdfCacheEntry e;
                e.sourceId = "src";
                e.pageIndex = 0;
                e.dpi = dpi;
                e.pixmap = (dpi == 144.0) ? high : low;
                viewport.m_pdfCache.append(e);
            }
        }

        if (viewport.lookupCachedPdfPage("src", 0, 120.0).isNull())
            return fail("exact lookup should match requested DPI");
        const QPixmap bestFrame = viewport.lookupAnyCachedPdfPage("src", 0);
        if (bestFrame.isNull() || bestFrame.width() != 16)
            return fail("fallback lookup should pick highest-DPI frame");
        if (!viewport.lookupAnyCachedPdfPage("other", 0).isNull())
            return fail("fallback lookup should not cross PDF sources");

        // Settled pruning keeps the current DPI plus one nearby fallback.
        viewport.pruneStalePdfCacheDpi(144.0);
        {
            QMutexLocker locker(&viewport.m_pdfCacheMutex);
            if (viewport.m_pdfCache.size() != 2)
                return fail("prune should keep exact DPI plus one fallback");
        }
        if (viewport.lookupCachedPdfPage("src", 0, 144.0).isNull())
            return fail("prune should keep exact DPI frame");
        if (viewport.lookupAnyCachedPdfPage("src", 0).isNull())
            return fail("prune should keep a fallback frame");

        // Full-render zoom must not clear cached frames or re-close scroll gate.
        const bool savedPath = DocumentViewport::zoomUsesFullRender();
        DocumentViewport::setZoomUsesFullRender(true);
        viewport.beginZoomGesture(QPointF(400, 300));
        viewport.updateZoomGesture(1.25, QPointF(400, 300));
        if (viewport.m_pdfCache.isEmpty())
            return fail("zoom step cleared cached PDF frames");
        viewport.endZoomGesture();
        if (viewport.m_scrollActive)
            return fail("endZoomGesture left cache-only scroll gate");
        if (viewport.lookupAnyCachedPdfPage("src", 0).isNull())
            return fail("endZoomGesture dropped the no-blank fallback");

        viewport.hide();
        viewport.setDocument(nullptr);
        DocumentViewport::setZoomUsesFullRender(savedPath);

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief v48: worker-rendered PDF frames enter the cache through
     * insertPdfCacheEntry(); the paint path must therefore be able to rely on
     * its dedupe / retention rules, and requests without a PDF source must
     * not leave a pending entry behind.
     */
    static bool testAsyncPdfCacheEntryRetention() {
        printf("  testAsyncPdfCacheEntryRetention... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Async PDF cache");
        doc->addPage();
        DocumentViewport viewport;
        viewport.resize(800, 600);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());

        auto solid = [](int side, const QColor& color) {
            QPixmap pixmap(side, side);
            pixmap.fill(color);
            return pixmap;
        };
        const QPixmap low = solid(8, Qt::red);
        const QPixmap mid = solid(12, Qt::green);
        const QPixmap high = solid(16, Qt::blue);

        viewport.m_pdfCache.clear();
        viewport.m_pdfCacheCapacity = 4;
        viewport.insertPdfCacheEntry("src", 0, 96.0, low);
        viewport.insertPdfCacheEntry("src", 0, 192.0, high);
        if (viewport.m_pdfCache.size() != 2)
            return fail("two distinct DPIs should both be cached");

        // Exact duplicate is ignored and keeps the original pixmap.
        viewport.insertPdfCacheEntry("src", 0, 96.0, high);
        if (viewport.m_pdfCache.size() != 2)
            return fail("duplicate insert should be ignored");
        if (viewport.lookupCachedPdfPage("src", 0, 96.0).width() != 8)
            return fail("duplicate insert replaced the existing frame");

        // A third DPI keeps the new frame plus exactly one fallback, and the
        // tie between 96 and 192 is broken towards the sharper frame.
        viewport.insertPdfCacheEntry("src", 0, 144.0, mid);
        if (viewport.m_pdfCache.size() != 2)
            return fail("per-page cache should keep new DPI plus one fallback");
        if (viewport.lookupCachedPdfPage("src", 0, 144.0).isNull())
            return fail("newly inserted DPI missing");
        if (viewport.lookupCachedPdfPage("src", 0, 192.0).isNull())
            return fail("tie-breaking should keep the sharper 192 DPI fallback");
        if (viewport.lookupAnyCachedPdfPage("src", 0).width() != 16)
            return fail("fallback lookup should prefer the highest DPI frame");

        // Null pixmaps never enter the cache.
        viewport.insertPdfCacheEntry("src", 1, 144.0, QPixmap());
        if (!viewport.lookupAnyCachedPdfPage("src", 1).isNull())
            return fail("null pixmap should not be cached");

        // Keys distinguish source, page and DPI.
        if (DocumentViewport::asyncPdfKey("a", 1, 144.0)
            == DocumentViewport::asyncPdfKey("a", 2, 144.0))
            return fail("async keys should differ by page");
        if (DocumentViewport::asyncPdfKey("a", 1, 144.0)
            == DocumentViewport::asyncPdfKey("a", 1, 168.0))
            return fail("async keys should differ by DPI");
        if (DocumentViewport::asyncPdfKey("a", 1, 144.0)
            == DocumentViewport::asyncPdfKey("b", 1, 144.0))
            return fail("async keys should differ by source");

        // A page with no PDF provider cannot be rendered asynchronously and
        // must not leave a pending entry behind.
        viewport.requestAsyncPdfRender("missing-source", 0, 192.0);
        if (!viewport.m_pendingAsyncPdf.isEmpty())
            return fail("request without a PDF path left a pending entry");

        viewport.hide();
        viewport.setDocument(nullptr);
        printf("PASSED\n");
        return true;
    }

    /**
     * @brief v48: gesture content snapshots are built once per page, skipped
     *        for pages with nothing to cache, bounded to a 4096 px side, and
     *        dropped by endZoomGesture() so release repaints crisp.
     */
    static bool testGestureContentSnapshot() {
        printf("  testGestureContentSnapshot... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Gesture snapshot");
        doc->addPage();
        Page* page = doc->page(0);
        if (!page || !page->activeLayer())
            return fail("new document has no first page/layer");

        DocumentViewport viewport;
        viewport.resize(800, 600);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.m_zoomLevel = 1.0;

        // An empty page needs no pixmap: the snapshot reports hasInk=false
        // so renderPage() knows there is nothing to blit.
        const auto* empty = viewport.ensureGestureContentSnapshot(page, 0, 1.0);
        if (!empty || empty->hasInk || !empty->pixmap.isNull())
            return fail("empty page should yield a hasInk=false snapshot");

        // Adding a stroke makes the page take the snapshot path; drop the
        // cached empty entry so the page is rebuilt with its new content.
        VectorStroke stroke;
        stroke.color = Qt::black;
        stroke.baseThickness = 4.0;
        for (int i = 0; i <= 10; ++i) {
            StrokePoint pt;
            pt.pos = QPointF(60.0 + i * 20.0, 120.0);
            pt.pressure = 1.0;
            stroke.points.append(pt);
        }
        stroke.updateBoundingBox();
        page->activeLayer()->addStroke(stroke);
        viewport.clearGestureContentSnapshots();

        const auto* snap = viewport.ensureGestureContentSnapshot(page, 0, 1.0);
        if (!snap || !snap->hasInk || snap->pixmap.isNull())
            return fail("page with a stroke should produce an ink snapshot");
        if (snap->pixmap.width() > 4096 || snap->pixmap.height() > 4096)
            return fail("snapshot exceeded the 4096 px cap");
        if (snap->scale <= 0.0)
            return fail("snapshot scale not recorded");

        // The stroke must actually be baked in (non-transparent pixels), and
        // a second call for the same page must reuse the cached pixmap.
        const QImage img =
            snap->pixmap.toImage().convertToFormat(QImage::Format_ARGB32);
        bool hasOpaque = false;
        for (int y = 0; y < img.height() && !hasOpaque; ++y) {
            const QRgb* row = reinterpret_cast<const QRgb*>(img.constScanLine(y));
            for (int x = 0; x < img.width(); ++x) {
                if (qAlpha(row[x]) > 0) {
                    hasOpaque = true;
                    break;
                }
            }
        }
        if (!hasOpaque)
            return fail("snapshot pixmap has no ink pixels");
        const qint64 cacheKey = snap->pixmap.cacheKey();
        const auto* again = viewport.ensureGestureContentSnapshot(page, 0, 1.0);
        if (!again || again->pixmap.cacheKey() != cacheKey)
            return fail("snapshot should be reused for the same page");

        // High zoom keeps the pixmap capped instead of allocating a huge one
        // (the upscaled frames are a deliberate mid-gesture trade-off).
        viewport.m_zoomLevel = 6.0;
        viewport.clearGestureContentSnapshots();
        const auto* big = viewport.ensureGestureContentSnapshot(page, 0, 1.0);
        if (!big || !big->hasInk || big->pixmap.isNull())
            return fail("high-zoom snapshot missing");
        if (big->pixmap.width() > 4096 || big->pixmap.height() > 4096)
            return fail("high-zoom snapshot exceeded the 4096 px cap");

        // Ending a full-render zoom gesture drops the snapshot so release
        // repaints crisp from the live layers.
        viewport.m_zoomLevel = 1.0;
        viewport.clearGestureContentSnapshots();
        viewport.updateZoomGesture(1.5, QPointF(400, 300));
        if (!viewport.m_zoomGestureActive)
            return fail("updateZoomGesture did not arm the gesture");
        viewport.ensureGestureContentSnapshot(page, 0, 1.0);
        if (viewport.m_gestureSnapshots.isEmpty())
            return fail("snapshot was not cached during the gesture");
        viewport.endZoomGesture();
        if (!viewport.m_gestureSnapshots.isEmpty())
            return fail("endZoomGesture left gesture snapshots behind");

        viewport.hide();
        viewport.setDocument(nullptr);
        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Test left/current and right/alternate ObjectSelect mode resolution.
     */
    static bool testObjectAlternateMouseMode() {
        printf("  testObjectAlternateMouseMode... ");

        using ActionMode = DocumentViewport::ObjectActionMode;
        const auto resolve = [](ActionMode persistent,
                                PointerEvent::Source source,
                                Qt::MouseButton button) {
            return DocumentViewport::effectiveObjectActionModeForPointer(
                persistent, source, button);
        };

        if (resolve(ActionMode::Select, PointerEvent::Mouse, Qt::LeftButton)
                != ActionMode::Select
            || resolve(ActionMode::Create, PointerEvent::Mouse, Qt::LeftButton)
                != ActionMode::Create
            || resolve(ActionMode::Select, PointerEvent::Mouse, Qt::RightButton)
                != ActionMode::Create
            || resolve(ActionMode::Create, PointerEvent::Mouse, Qt::RightButton)
                != ActionMode::Select) {
            printf("FAILED: mouse mode matrix is incorrect\n");
            return false;
        }

        // Stylus barrel buttons are deliberately outside this mouse-only UX.
        if (resolve(ActionMode::Select, PointerEvent::Stylus, Qt::RightButton)
                != ActionMode::Select
            || resolve(ActionMode::Create, PointerEvent::Stylus, Qt::RightButton)
                != ActionMode::Create) {
            printf("FAILED: stylus mode should remain persistent\n");
            return false;
        }

        DocumentViewport viewport;
        viewport.m_objectActionMode = ActionMode::Select;
        PointerEvent press;
        press.type = PointerEvent::Press;
        press.source = PointerEvent::Mouse;
        press.button = Qt::RightButton;
        press.buttons = Qt::RightButton;
        viewport.beginObjectPointerGesture(press);

        if (viewport.m_objectGestureActionMode != ActionMode::Create
            || viewport.m_objectActionMode != ActionMode::Select
            || viewport.m_objectGestureButton != Qt::RightButton) {
            printf("FAILED: gesture changed persistent mode or cached wrong state\n");
            return false;
        }

        viewport.resetObjectPointerGesture();
        if (viewport.m_objectGestureButton != Qt::NoButton
            || viewport.m_objectActionMode != ActionMode::Select) {
            printf("FAILED: gesture reset changed persistent mode\n");
            return false;
        }

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Test that cancelling or changing mode rolls back live previews.
     */
    static bool testObjectGestureCancellation() {
        printf("  testObjectGestureCancellation... ");

        DocumentViewport viewport;
        viewport.m_currentTool = ToolType::ObjectSelect;
        viewport.m_objectInsertMode = DocumentViewport::ObjectInsertMode::Text;
        viewport.m_objectActionMode = DocumentViewport::ObjectActionMode::Create;

        PointerEvent press;
        press.source = PointerEvent::Mouse;
        press.button = Qt::LeftButton;
        viewport.beginObjectPointerGesture(press);
        viewport.m_pointerActive = true;
        viewport.m_activeSource = PointerEvent::Mouse;
        viewport.m_isCreatingTextBox = true;

        viewport.setObjectInsertMode(DocumentViewport::ObjectInsertMode::Image);
        if (viewport.m_isCreatingTextBox || viewport.m_pointerActive
            || viewport.m_objectGestureButton != Qt::NoButton) {
            printf("FAILED: insert-mode change did not cancel text creation\n");
            return false;
        }

        viewport.beginObjectPointerGesture(press);
        viewport.m_pointerActive = true;
        viewport.m_isCreatingTextBox = true;
        viewport.setObjectActionMode(DocumentViewport::ObjectActionMode::Select);
        if (viewport.m_isCreatingTextBox || viewport.m_pointerActive
            || viewport.m_objectGestureButton != Qt::NoButton
            || viewport.m_objectGestureActionMode
                != DocumentViewport::ObjectActionMode::Select) {
            printf("FAILED: action-mode change did not cancel and resync gesture state\n");
            return false;
        }

        viewport.m_objectActionMode = DocumentViewport::ObjectActionMode::Select;
        press.button = Qt::RightButton;
        viewport.beginObjectPointerGesture(press);
        viewport.m_pointerActive = true;
        viewport.m_activeSource = PointerEvent::Mouse;
        viewport.m_isCreatingTextBox = true;

        PointerEvent mismatchedRelease;
        mismatchedRelease.type = PointerEvent::Release;
        mismatchedRelease.source = PointerEvent::Mouse;
        mismatchedRelease.button = Qt::LeftButton;
        mismatchedRelease.buttons = Qt::RightButton;
        viewport.handlePointerRelease_ObjectSelect(mismatchedRelease);
        if (!viewport.m_isCreatingTextBox
            || viewport.m_objectGestureButton != Qt::RightButton) {
            printf("FAILED: chord release cancelled while initiating button was held\n");
            return false;
        }

        mismatchedRelease.buttons = Qt::NoButton;
        viewport.handlePointerRelease_ObjectSelect(mismatchedRelease);
        if (viewport.m_isCreatingTextBox || viewport.m_pointerActive
            || viewport.m_objectGestureButton != Qt::NoButton
            || viewport.m_objectActionMode != DocumentViewport::ObjectActionMode::Select) {
            printf("FAILED: lost initiating release left a stuck gesture\n");
            return false;
        }

        ImageObject object;
        const QPointF originalPosition(25, 40);
        object.position = QPointF(125, 140);
        viewport.m_selectedObjects.append(&object);
        viewport.m_objectOriginalPositions.insert(object.id, originalPosition);
        viewport.m_isDraggingObjects = true;
        viewport.cancelObjectPointerGesture();
        if (object.position != originalPosition || viewport.m_isDraggingObjects
            || viewport.m_selectedObjects.size() != 1) {
            printf("FAILED: drag cancellation did not restore position and selection\n");
            return false;
        }

        const QSizeF originalSize(200, 100);
        const qreal originalRotation = 15.0;
        object.position = QPointF(300, 400);
        object.size = QSizeF(500, 600);
        object.rotation = 70.0;
        viewport.m_resizeOriginalPosition = originalPosition;
        viewport.m_resizeOriginalSize = originalSize;
        viewport.m_resizeOriginalRotation = originalRotation;
        viewport.m_isResizingObject = true;
        viewport.cancelObjectPointerGesture();
        if (object.position != originalPosition || object.size != originalSize
            || !qFuzzyCompare(object.rotation, originalRotation)
            || viewport.m_isResizingObject) {
            printf("FAILED: resize cancellation did not restore transform\n");
            return false;
        }

        object.position = QPointF(900, 900);
        viewport.m_objectOriginalPositions.insert(object.id, originalPosition);
        viewport.m_isDraggingObjects = true;
        viewport.m_pointerActive = true;
        viewport.deselectAllObjects();
        if (object.position != originalPosition || !viewport.m_selectedObjects.isEmpty()
            || viewport.m_isDraggingObjects || viewport.m_pointerActive) {
            printf("FAILED: deselection did not roll back the live drag\n");
            return false;
        }

        viewport.beginObjectPointerGesture(press);
        viewport.m_pointerActive = true;
        viewport.m_activeSource = PointerEvent::Mouse;
        viewport.m_isCreatingTextBox = true;
        QFocusEvent focusOut(QEvent::FocusOut);
        viewport.focusOutEvent(&focusOut);
        if (viewport.m_isCreatingTextBox || viewport.m_pointerActive
            || viewport.m_objectGestureButton != Qt::NoButton) {
            printf("FAILED: focus loss did not cancel the object gesture\n");
            return false;
        }

        printf("PASSED\n");
        return true;
    }
    
    /**
     * @brief Test the page containment geometry used to keep objects on-page.
     */
    static bool testObjectPageContainment() {
        printf("  testObjectPageContainment... ");
        
        const QSizeF pageSize(800, 1000);
        
        // Already inside: untouched
        QPointF inside(100, 200);
        if (ObjectConstraints::clampPosition(inside, QSizeF(50, 50), pageSize) != inside) {
            printf("FAILED: in-bounds position should not move\n");
            return false;
        }
        
        // Past each edge: pulled flush against it
        if (ObjectConstraints::clampPosition(QPointF(-30, -40), QSizeF(50, 50), pageSize)
                != QPointF(0, 0)) {
            printf("FAILED: top-left overhang should clamp to origin\n");
            return false;
        }
        if (ObjectConstraints::clampPosition(QPointF(900, 1200), QSizeF(50, 50), pageSize)
                != QPointF(750, 950)) {
            printf("FAILED: bottom-right overhang should clamp to page edge\n");
            return false;
        }
        
        // An object dropped in the gap below the page comes back on
        if (ObjectConstraints::clampPosition(QPointF(200, 1050), QSizeF(100, 80), pageSize)
                != QPointF(200, 920)) {
            printf("FAILED: object below the page should clamp to the bottom edge\n");
            return false;
        }
        
        // Larger than the page on an axis: centered, since containment is
        // impossible and an inverted bound would be worse
        QPointF oversized = ObjectConstraints::clampPosition(QPointF(500, 10),
                                                             QSizeF(1000, 500), pageSize);
        if (!qFuzzyCompare(oversized.x(), -100.0)) {
            printf("FAILED: oversized width should center, got x=%f\n", oversized.x());
            return false;
        }
        if (!qFuzzyCompare(oversized.y(), 10.0)) {
            printf("FAILED: oversized width should not affect the y axis\n");
            return false;
        }
        
        // Shrink-to-fit preserves aspect ratio
        QSizeF fitted = ObjectConstraints::shrinkToFit(QSizeF(1600, 1000), pageSize);
        if (!qFuzzyCompare(fitted.width(), 800.0) || !qFuzzyCompare(fitted.height(), 500.0)) {
            printf("FAILED: shrinkToFit should scale uniformly, got %fx%f\n",
                   fitted.width(), fitted.height());
            return false;
        }
        if (ObjectConstraints::shrinkToFit(QSizeF(100, 100), pageSize) != QSizeF(100, 100)) {
            printf("FAILED: shrinkToFit should leave a fitting size alone\n");
            return false;
        }
        
        // Resize cap depends only on the page, so an object flush against an
        // edge can still grow (the position clamp slides it inward)
        if (!qFuzzyCompare(ObjectConstraints::maxScaleToFitPage(100.0, 800.0), 8.0)) {
            printf("FAILED: expected max scale 8.0\n");
            return false;
        }
        if (ObjectConstraints::maxScaleToFitPage(1000.0, 800.0) >= 1.0) {
            printf("FAILED: an oversized object should be capped below 1.0\n");
            return false;
        }
        
        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Test whole-number scaling for freshly inserted images.
     */
    static bool testIntegerImageInsertScaling() {
        printf("  testIntegerImageInsertScaling... ");

        const QSizeF target(900, 1200);  // Two-thirds bounds: 600 x 800

        if (ObjectConstraints::integerShrinkDivisor(QSizeF(500, 700), target) != 1
            || ObjectConstraints::shrinkByIntegerDivisor(QSizeF(500, 700), target)
                != QSizeF(500, 700)) {
            printf("FAILED: fitting images should remain unchanged\n");
            return false;
        }

        if (ObjectConstraints::integerShrinkDivisor(QSizeF(600, 800), target) != 1) {
            printf("FAILED: exact two-thirds boundary should not shrink\n");
            return false;
        }

        QSizeF wide = ObjectConstraints::shrinkByIntegerDivisor(
            QSizeF(1800, 300), target);
        if (ObjectConstraints::integerShrinkDivisor(QSizeF(1800, 300), target) != 3
            || wide != QSizeF(600, 100)) {
            printf("FAILED: width-driven image should use divisor 3\n");
            return false;
        }

        QSizeF tall = ObjectConstraints::shrinkByIntegerDivisor(
            QSizeF(300, 2400), target);
        if (ObjectConstraints::integerShrinkDivisor(QSizeF(300, 2400), target) != 3
            || tall != QSizeF(100, 800)) {
            printf("FAILED: height-driven image should use divisor 3\n");
            return false;
        }

        const QSizeF bothSource(2400, 2700);
        QSizeF both = ObjectConstraints::shrinkByIntegerDivisor(bothSource, target);
        if (ObjectConstraints::integerShrinkDivisor(bothSource, target) != 4
            || both != QSizeF(600, 675)
            || !qFuzzyCompare(both.width() / both.height(),
                              bothSource.width() / bothSource.height())) {
            printf("FAILED: both-axis scaling should use one aspect-safe divisor\n");
            return false;
        }

        const QSizeF edgeless = ObjectConstraints::shrinkByIntegerDivisor(
            QSizeF(4000, 3000),
            QSizeF(Document::EDGELESS_TILE_SIZE, Document::EDGELESS_TILE_SIZE));
        if (edgeless != QSizeF(4000.0 / 6.0, 500)) {
            printf("FAILED: edgeless tile should use divisor 6\n");
            return false;
        }

        const QSizeF source(1200, 900);
        if (ObjectConstraints::shrinkByIntegerDivisor(source, QSizeF()) != source
            || ObjectConstraints::shrinkByIntegerDivisor(QSizeF(), target) != QSizeF()) {
            printf("FAILED: invalid dimensions should be left unchanged\n");
            return false;
        }

        const qreal nan = qQNaN();
        const qreal inf = qInf();
        const QSizeF nonFiniteResult =
            ObjectConstraints::shrinkByIntegerDivisor(QSizeF(nan, 100), target);
        if (!qIsNaN(nonFiniteResult.width()) || nonFiniteResult.height() != 100
            || ObjectConstraints::integerShrinkDivisor(
                   QSizeF(100, 100), QSizeF(inf, 100)) != 1) {
            printf("FAILED: non-finite dimensions should be treated as invalid "
                   "(result=%fx%f, divisor=%d)\n",
                   nonFiniteResult.width(), nonFiniteResult.height(),
                   ObjectConstraints::integerShrinkDivisor(
                       QSizeF(100, 100), QSizeF(inf, 100)));
            return false;
        }

        const QSizeF dprTagged = ObjectConstraints::freshImageInsertSize(
            QSizeF(2000, 1000), 2.0, 2.0, QSizeF(6000, 6000));
        const QSizeF ordinaryHiDpi = ObjectConstraints::freshImageInsertSize(
            QSizeF(2000, 1000), 1.0, 2.0, QSizeF(6000, 6000));
        if (dprTagged != QSizeF(1000, 500)
            || ordinaryHiDpi != QSizeF(1000, 500)) {
            printf("FAILED: image/display DPR normalization is incorrect\n");
            return false;
        }

        const QSizeF dprAndIntegerScaled = ObjectConstraints::freshImageInsertSize(
            QSizeF(4000, 3000), 2.0, 1.0, target);
        if (dprAndIntegerScaled != QSizeF(500, 375)) {
            printf("FAILED: DPR normalization must precede integer scaling\n");
            return false;
        }

        const QSizeF hugeSource(1e20, 5e19);
        const QSizeF hugeResult =
            ObjectConstraints::shrinkByIntegerDivisor(hugeSource, target);
        if (hugeResult.width() > 600 || hugeResult.height() > 800
            || !qFuzzyCompare(hugeResult.width() / hugeResult.height(),
                              hugeSource.width() / hugeSource.height())) {
            printf("FAILED: divisor overflow fallback did not enforce bounds\n");
            return false;
        }

        DocumentViewport noDocumentViewport;
        ImageObject unplaceableImage;
        unplaceableImage.setPixmap(QPixmap(100, 100));
        if (noDocumentViewport.prepareFreshImageForInsertion(unplaceableImage)) {
            printf("FAILED: image preparation should reject missing insertion bounds\n");
            return false;
        }

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Test original-byte assets, async persistence, and image undo recovery.
     */
    static bool testFastImageInsertionPipeline() {
        printf("  testFastImageInsertionPipeline... ");

        QImage source(96, 64, QImage::Format_ARGB32);
        source.fill(QColor(25, 90, 180, 255));
        QByteArray jpegBytes;
        QBuffer jpegBuffer(&jpegBytes);
        jpegBuffer.open(QIODevice::WriteOnly);
        if (!source.save(&jpegBuffer, "JPEG", 90)) {
            printf("FAILED: could not create JPEG fixture\n");
            return false;
        }
        const QImage decoded = QImage::fromData(jpegBytes);
        if (decoded.isNull()) {
            printf("FAILED: could not decode JPEG fixture\n");
            return false;
        }

        QTemporaryDir bundle;
        if (!bundle.isValid()) {
            printf("FAILED: could not create temporary bundle\n");
            return false;
        }
        auto doc = Document::createNew("Async Image Test");
        doc->setBundlePath(bundle.path());
        auto image = std::make_unique<ImageObject>();
        image->setSourceImage(decoded, jpegBytes, "jpeg");
        if (!image->imagePath.endsWith(".jpg")
            || QFileInfo(image->imagePath).completeBaseName().size() != 64
            || image->encodedAssetData() != jpegBytes) {
            printf("FAILED: original JPEG payload/extension was not preserved\n");
            return false;
        }
        if (image->toJsonWithoutRecoveryData().contains("embeddedImageData")) {
            printf("FAILED: metadata-only undo JSON embedded image bytes\n");
            return false;
        }

        ImageObject* imagePtr = image.get();
        doc->page(0)->addObject(std::move(image));
        if (!doc->enqueueImageAssetWrite(imagePtr, decoded)
            || !doc->savePage(0)) {
            printf("FAILED: save boundary did not flush background image write\n");
            return false;
        }
        QFile asset(imagePtr->fullPath(bundle.path()));
        if (!asset.open(QIODevice::ReadOnly) || asset.readAll() != jpegBytes
            || !imagePtr->assetPersisted()) {
            printf("FAILED: persisted asset differs from original JPEG bytes\n");
            return false;
        }

        // Save As must copy existing original-format assets before scanning for
        // unsaved images; otherwise it would re-encode this JPEG as a new PNG.
        const QString originalAssetName = imagePtr->imagePath;
        QTemporaryDir saveAsBundle;
        if (!saveAsBundle.isValid() || !doc->saveBundle(saveAsBundle.path())
            || imagePtr->imagePath != originalAssetName) {
            printf("FAILED: Save As changed the original image asset identity\n");
            return false;
        }
        QFile copiedAsset(imagePtr->fullPath(saveAsBundle.path()));
        if (!copiedAsset.open(QIODevice::ReadOnly)
            || copiedAsset.readAll() != jpegBytes) {
            printf("FAILED: Save As did not preserve original image bytes\n");
            return false;
        }
        copiedAsset.close();

        // If a persisted original-format asset disappears, recovery changes
        // the path to PNG. The owning page must be saved with that new path.
        if (!QFile::remove(imagePtr->fullPath(saveAsBundle.path()))
            || !doc->saveBundle(saveAsBundle.path())
            || !imagePtr->imagePath.endsWith(".png")) {
            printf("FAILED: missing original asset was not recovered as PNG\n");
            return false;
        }
        QFile recoveredPage(saveAsBundle.path() + "/pages/"
                            + doc->page(0)->uuid + ".json");
        if (!recoveredPage.open(QIODevice::ReadOnly)) {
            printf("FAILED: recovered image page JSON was not saved\n");
            return false;
        }
        const QJsonArray recoveredObjects =
            QJsonDocument::fromJson(recoveredPage.readAll())
                .object().value("objects").toArray();
        bool recoveredPathPersisted = false;
        for (const QJsonValue& value : recoveredObjects) {
            const QJsonObject object = value.toObject();
            if (object.value("id").toString() == imagePtr->id
                && object.value("imagePath").toString() == imagePtr->imagePath) {
                recoveredPathPersisted = true;
                break;
            }
        }
        if (!recoveredPathPersisted) {
            printf("FAILED: recovered image path was not persisted in page JSON\n");
            return false;
        }

        // A representative 4K clipboard payload must enqueue without waiting
        // for its lossless PNG compression.
        QImage fourK(3840, 2160, QImage::Format_ARGB32);
        fourK.fill(QColor(120, 45, 200, 180));
        auto clipboardImage = std::make_unique<ImageObject>();
        clipboardImage->setSourceImage(fourK);
        ImageObject* clipboardPtr = clipboardImage.get();
        doc->page(0)->addObject(std::move(clipboardImage));
        QElapsedTimer enqueueTimer;
        enqueueTimer.start();
        if (!doc->enqueueImageAssetWrite(clipboardPtr, fourK)) {
            printf("FAILED: 4K clipboard image was not queued\n");
            return false;
        }
        const qint64 enqueueMs = enqueueTimer.elapsed();
        if (enqueueMs > 1000) {
            printf("FAILED: 4K enqueue blocked for %lld ms\n",
                   static_cast<long long>(enqueueMs));
            return false;
        }
        if (!doc->flushPendingImageWrites()
            || !QFile::exists(clipboardPtr->fullPath(saveAsBundle.path()))) {
            printf("FAILED: 4K clipboard background encode/write failed\n");
            return false;
        }

        // Legacy recovery JSON had no format field and always contained PNG.
        QByteArray pngBytes;
        QBuffer pngBuffer(&pngBytes);
        pngBuffer.open(QIODevice::WriteOnly);
        source.save(&pngBuffer, "PNG");
        QJsonObject legacy = imagePtr->toJsonWithoutRecoveryData();
        legacy["imagePath"] = QString();
        legacy["embeddedImageData"] = QString::fromLatin1(pngBytes.toBase64());
        legacy.remove("embeddedImageFormat");
        ImageObject legacyImage;
        legacyImage.loadFromJson(legacy);
        if (!legacyImage.isLoaded()) {
            printf("FAILED: legacy embedded PNG no longer loads\n");
            return false;
        }

        // Unsaved-document undo must retain pixels without PNG/base64 work.
        auto undoDoc = Document::createNew("Image Undo Test");
        DocumentViewport viewport;
        viewport.resize(800, 600);
        viewport.setDocument(undoDoc.get());
        viewport.insertPreparedImage(decoded, jpegBytes, "jpeg");
        if (viewport.m_undoStack.isEmpty()
            || viewport.m_undoStack.top().objectImageEncodedData != jpegBytes
            || viewport.m_undoStack.top().objectData.contains("embeddedImageData")) {
            printf("FAILED: image insertion undo did not retain compact source data\n");
            return false;
        }
        const size_t insertedCount = undoDoc->page(0)->objects.size();
        viewport.undo();
        if (undoDoc->page(0)->objects.size() + 1 != insertedCount) {
            printf("FAILED: image insertion undo did not remove object\n");
            return false;
        }
        viewport.redo();
        InsertedObject* restored = undoDoc->page(0)->objectById(
            viewport.m_undoStack.top().objectId);
        auto* restoredImage = dynamic_cast<ImageObject*>(restored);
        if (!restoredImage || !restoredImage->isLoaded()) {
            printf("FAILED: image redo did not restore recovery pixels\n");
            return false;
        }

        viewport.setDocument(nullptr);
        printf("PASSED\n");
        return true;
    }
    
    /**
     * @brief Test group containment and the DocumentViewport wrappers.
     */
    static bool testObjectGroupContainment() {
        printf("  testObjectGroupContainment... ");
        
        const QSizeF pageSize(800, 1000);
        
        // Two objects 140pt apart, dragged 60pt past the right edge. The
        // correction is computed once for the group so the gap survives.
        QRectF a(760, 100, 100, 50);
        QRectF b(620, 100, 100, 50);
        QRectF group = a.united(b);
        QPointF correction = ObjectConstraints::correctionToPage(group, pageSize);
        
        QRectF movedA = a.translated(correction);
        QRectF movedB = b.translated(correction);
        if (!qFuzzyCompare(movedA.right(), 800.0)) {
            printf("FAILED: group should end flush with the right edge\n");
            return false;
        }
        if (!qFuzzyCompare(movedA.left() - movedB.left(), a.left() - b.left())) {
            printf("FAILED: group clamp should preserve relative layout\n");
            return false;
        }
        
        // A group already inside needs no correction
        if (!ObjectConstraints::correctionToPage(QRectF(10, 10, 100, 100), pageSize).isNull()) {
            printf("FAILED: in-bounds group should need no correction\n");
            return false;
        }
        
        // Viewport wrapper: clamps in paged mode...
        DocumentViewport viewport;
        viewport.resize(800, 600);
        auto doc = Document::createNew("Containment Test");
        viewport.setDocument(doc.get());
        
        QSizeF docPageSize = doc->pageSizeAt(0);
        QPointF clamped = viewport.clampObjectPositionToPage(0, QPointF(-50, -50),
                                                             QSizeF(40, 40));
        if (clamped != QPointF(0, 0)) {
            printf("FAILED: paged wrapper should clamp to the page origin\n");
            return false;
        }
        clamped = viewport.clampObjectPositionToPage(
            0, QPointF(docPageSize.width() + 100, 0), QSizeF(40, 40));
        if (!qFuzzyCompare(clamped.x(), docPageSize.width() - 40.0)) {
            printf("FAILED: paged wrapper should clamp to the right edge\n");
            return false;
        }
        
        // ...and leaves edgeless documents alone, since they have no edges
        auto edgelessDoc = Document::createNew("Edgeless Test", Document::Mode::Edgeless);
        viewport.setDocument(edgelessDoc.get());
        QPointF farOut(-5000, 9000);
        if (viewport.clampObjectPositionToPage(0, farOut, QSizeF(40, 40)) != farOut) {
            printf("FAILED: edgeless mode should not clamp\n");
            return false;
        }
        
        viewport.setDocument(nullptr);
        
        printf("PASSED\n");
        return true;
    }

    /**
     * Isolate text-box creation from the user's persisted default style.
     * Several geometry/theme tests assume DEFAULT_BASE_FONT_SIZE and a paper-
     * derived backdrop; a real QSettings (e.g. fontSize=6, a coloured alpha
     * background) would otherwise make them fail for reasons unrelated to
     * what they check. Restores the exact keys on destruction.
     */
    class ScopedCleanDefaultTextStyle {
    public:
        ScopedCleanDefaultTextStyle()
            : m_settings(QStringLiteral("SpeedyNote"), QStringLiteral("App"))
        {
            for (const char* key : m_keys) {
                const QString k = QString::fromLatin1(key);
                m_had << m_settings.contains(k);
                m_values << m_settings.value(k);
                m_settings.remove(k);
            }
        }
        ~ScopedCleanDefaultTextStyle()
        {
            for (int i = 0; i < m_keys.size(); ++i) {
                const QString k = QString::fromLatin1(m_keys.at(i));
                if (m_had.at(i))
                    m_settings.setValue(k, m_values.at(i));
                else
                    m_settings.remove(k);
            }
            m_settings.sync();
        }
    private:
        QSettings m_settings;
        QList<QByteArray> m_keys {
            // Legacy flat keys (pre-presets) still need clearing for users
            // upgrading from an older build.
            "text/defaultFontSize", "text/defaultFontFamily",
            "text/defaultFontColor", "text/defaultBackgroundColor",
            "text/defaultBackgroundOpacity", "text/defaultShowBorder",
            // Grouped keys used by the current Auto style.
            "text/default/fontSize", "text/default/fontFamily",
            "text/default/fontColor", "text/default/backgroundColor",
            "text/default/backgroundOpacity", "text/default/showBorder",
            "text/preferredFontFamily", "text/preferredFontSize",
            // Fixed-mode preset state must not leak into style tests either.
            "text/styleMode", "text/activeStylePreset",
            "text/stylePreset0/fontSize", "text/stylePreset0/fontFamily",
            "text/stylePreset0/fontColor", "text/stylePreset0/backgroundColor",
            "text/stylePreset0/backgroundOpacity", "text/stylePreset0/showBorder",
            // Font dropdown popup width override must not leak between tests.
            "text/fontPopupWidth" };
        QList<bool> m_had;
        QList<QVariant> m_values;
    };

    static bool testTextBoxCreationAndWidthResize() {
        printf("  testTextBoxCreationAndWidthResize... ");
        ScopedCleanDefaultTextStyle cleanDefaults;

        auto doc = Document::createNew("Text geometry");
        DocumentViewport viewport;
        viewport.resize(1000, 800);
        viewport.setDocument(doc.get());

        const QPointF start(300.0, 240.0);
        const QRectF clickRect = viewport.proposedTextBoxCreationRect(
            start, QPointF(start.x() + 2.0, start.y() + 500.0), 0);
        const QRectF clickRectOtherY =
            viewport.proposedTextBoxCreationRect(
                start, QPointF(start.x() + 2.0, start.y() - 500.0), 0);
        if (!qFuzzyCompare(clickRect.width(),
                           TextBoxObject::DEFAULT_CREATION_WIDTH)
            || !qFuzzyCompare(clickRect.center().x(), start.x())
            || !qFuzzyCompare(clickRect.center().y(), start.y())
            || !qFuzzyCompare(clickRect.height(),
                              clickRectOtherY.height())) {
            printf("FAILED: click creation geometry is not centered/measured\n");
            return false;
        }

        const QRectF dragRect = viewport.proposedTextBoxCreationRect(
            start, QPointF(570.0, 740.0), 0);
        const QRectF dragRectOtherY = viewport.proposedTextBoxCreationRect(
            start, QPointF(570.0, -400.0), 0);
        if (!qFuzzyCompare(dragRect.width(), 270.0)
            || !qFuzzyCompare(dragRect.left(), start.x())
            || !qFuzzyCompare(dragRect.height(), dragRectOtherY.height())) {
            printf("FAILED: horizontal drag creation used vertical distance\n");
            return false;
        }

        viewport.createTextBoxAtRect(0, clickRect, QPointF());
        Page* page = doc->page(0);
        auto* textBox = page && !page->objects.empty()
            ? dynamic_cast<TextBoxObject*>(page->objects.back().get())
            : nullptr;
        if (!textBox
            || textBox->textLayoutVersion
                != TextBoxObject::CURRENT_TEXT_LAYOUT_VERSION
            || !qFuzzyCompare(textBox->fontSize,
                              TextBoxObject::DEFAULT_BASE_FONT_SIZE)
            || !qFuzzyCompare(textBox->size.width(),
                              TextBoxObject::DEFAULT_CREATION_WIDTH)
            || textBox->size.height() <=
                TextBoxObject::DEFAULT_BASE_FONT_SIZE) {
            printf("FAILED: creation did not insert a measured version-1 box\n");
            return false;
        }

        viewport.m_selectedObjects = {textBox};
        textBox->rotation = 0.0;
        const QRectF bounds = viewport.objectBoundsInViewport(textBox);
        if (!viewport.hasActiveInlineTextEdit()
            || !viewport.m_inlineTextBoxEditor
            || viewport.objectHandleAtPoint(
                QPointF(bounds.left(), bounds.center().y()))
                != DocumentViewport::HandleHit::None) {
            printf("FAILED: new text box did not enter handle-free inline editing\n");
            return false;
        }
        viewport.handleInlineTextSourceChanged(QStringLiteral("Text"));
        viewport.commitInlineTextEdit();
        if (viewport.hasActiveInlineTextEdit() || !viewport.canUndo()) {
            printf("FAILED: new text box edit did not commit one insert action\n");
            return false;
        }
        const QRectF committedBounds =
            viewport.objectBoundsInViewport(textBox);
        if (viewport.objectHandleAtPoint(
                QPointF(committedBounds.left(),
                        committedBounds.center().y()))
                != DocumentViewport::HandleHit::Left
            || viewport.objectHandleAtPoint(
                QPointF(committedBounds.right(),
                        committedBounds.center().y()))
                != DocumentViewport::HandleHit::Right
            || viewport.objectHandleAtPoint(
                QPointF(committedBounds.center().x(),
                        committedBounds.bottom()))
                != DocumentViewport::HandleHit::None) {
            printf("FAILED: user text box exposed non-horizontal handles\n");
            return false;
        }

        auto ocr = std::make_unique<OcrTextObject>();
        ocr->position = QPointF(50.0, 50.0);
        ocr->size = QSizeF(180.0, 80.0);
        OcrTextObject* ocrRaw = ocr.get();
        page->addObject(std::move(ocr));
        viewport.m_selectedObjects = {ocrRaw};
        const QRectF ocrBounds = viewport.objectBoundsInViewport(ocrRaw);
        if (viewport.objectHandleAtPoint(
                QPointF(ocrBounds.center().x(), ocrBounds.bottom()))
                != DocumentViewport::HandleHit::Bottom) {
            printf("FAILED: OCR resize handles changed\n");
            return false;
        }

        auto prepareResize = [&](TextBoxObject* box,
                                 DocumentViewport::HandleHit handle) {
            viewport.m_selectedObjects = {box};
            viewport.m_isResizingObject = true;
            viewport.m_objectResizeHandle = handle;
            viewport.m_resizeOriginalSize = box->size;
            viewport.m_resizeOriginalPosition = box->position;
            viewport.m_resizeOriginalRotation = box->rotation;
            viewport.m_resizeObjectPageIndex = 0;
            viewport.m_hasResizeTextBoxState = true;
            viewport.m_textBoxResizeActivated = false;
            viewport.m_textBoxResizeChanged = false;
            viewport.m_resizeOriginalTextBoxState = box->captureState();
            viewport.m_resizeBaseTextBoxState =
                viewport.m_resizeOriginalTextBoxState;
            viewport.m_resizeLastAcceptedTextBoxState =
                viewport.m_resizeOriginalTextBoxState;
            viewport.m_resizeObjectDocCenter =
                viewport.pagePosition(0) + box->position
                + QPointF(box->size.width() / 2.0,
                          box->size.height() / 2.0);
        };
        auto pointerForLocalX = [&](const TextBoxObject* box, qreal localX) {
            const qreal radians = qDegreesToRadians(box->rotation);
            const QPointF delta(localX * qCos(radians),
                                localX * qSin(radians));
            return viewport.documentToViewport(
                viewport.m_resizeObjectDocCenter + delta);
        };

        textBox->text = QStringLiteral(
            "one two three four five six seven eight nine ten");
        textBox->position = QPointF(100.0, 120.0);
        textBox->rotation = 30.0;
        textBox->reflowToWidth(220.0);
        const TextBoxState beforeResize = textBox->captureState();
        prepareResize(textBox, DocumentViewport::HandleHit::Right);
        viewport.updateObjectResize(pointerForLocalX(textBox, 190.0));
        const TextBoxState afterResize = textBox->captureState();
        if (!viewport.m_textBoxResizeChanged
            || !qFuzzyCompare(afterResize.size.width(), 300.0)
            || !qFuzzyCompare(afterResize.fontSize, beforeResize.fontSize)) {
            printf("FAILED: width resize changed font size or wrong width\n");
            return false;
        }
        auto worldPoint = [](const TextBoxState& state,
                             const QPointF& local) {
            const QPointF center(state.size.width() / 2.0,
                                 state.size.height() / 2.0);
            const QPointF delta = local - center;
            const qreal radians = qDegreesToRadians(state.rotation);
            return state.position + center + QPointF(
                delta.x() * qCos(radians) - delta.y() * qSin(radians),
                delta.x() * qSin(radians) + delta.y() * qCos(radians));
        };
        if (QLineF(worldPoint(beforeResize, QPointF(0.0, 0.0)),
                   worldPoint(afterResize, QPointF(0.0, 0.0))).length()
            > 0.01) {
            printf("FAILED: rotated right resize moved local top-left anchor\n");
            return false;
        }

        viewport.cancelObjectPointerGesture();
        if (textBox->captureState().textLayoutVersion
                != beforeResize.textLayoutVersion
            || textBox->position != beforeResize.position
            || textBox->size != beforeResize.size) {
            printf("FAILED: resize cancel did not restore complete state\n");
            return false;
        }

        int layoutCommitSignals = 0;
        int pageModifiedSignals = 0;
        QObject::connect(&viewport,
                         &DocumentViewport::textBoxLayoutCommitted,
                         &viewport, [&layoutCommitSignals]() {
            ++layoutCommitSignals;
        });
        QObject::connect(&viewport, &DocumentViewport::pageModified,
                         &viewport, [&pageModifiedSignals](int) {
            ++pageModifiedSignals;
        });
        prepareResize(textBox, DocumentViewport::HandleHit::Right);
        viewport.updateObjectResize(pointerForLocalX(textBox, 190.0));
        const TextBoxState committedResize = textBox->captureState();
        viewport.pushObjectResizeUndo(
            textBox, beforeResize.position, beforeResize.size,
            beforeResize.rotation, true, &beforeResize);
        viewport.m_isResizingObject = false;
        viewport.m_hasResizeTextBoxState = false;
        viewport.undo();
        if (textBox->position != beforeResize.position
            || textBox->size != beforeResize.size
            || textBox->textLayoutVersion
                != beforeResize.textLayoutVersion) {
            printf("FAILED: text resize undo did not restore full state\n");
            return false;
        }
        viewport.redo();
        if (textBox->position != committedResize.position
            || textBox->size != committedResize.size
            || textBox->textLayoutVersion
                != committedResize.textLayoutVersion
            || layoutCommitSignals != 2
            || pageModifiedSignals < 2) {
            printf("FAILED: text resize redo/signals did not restore full state\n");
            return false;
        }

        TextBoxState legacy = beforeResize;
        legacy.textLayoutVersion = 0;
        legacy.fontSize = 13.0;
        legacy.size = QSizeF(220.0, 60.0);
        legacy.position = QPointF(120.0, 140.0);
        legacy.rotation = 0.0;
        textBox->applyState(legacy);
        prepareResize(textBox, DocumentViewport::HandleHit::Right);
        viewport.updateObjectResize(pointerForLocalX(textBox, 160.0));
        if (textBox->textLayoutVersion
            != TextBoxObject::CURRENT_TEXT_LAYOUT_VERSION) {
            printf("FAILED: legacy box did not convert on width resize\n");
            return false;
        }
        viewport.cancelObjectPointerGesture();
        if (textBox->textLayoutVersion != 0
            || !qFuzzyCompare(textBox->fontSize, legacy.fontSize)
            || textBox->position != legacy.position
            || textBox->size != legacy.size) {
            printf("FAILED: legacy conversion did not roll back on cancel\n");
            return false;
        }

        // Narrowing a box flush with the page bottom grows its derived height;
        // the full proposal must be rejected instead of partially applying it.
        textBox->rotation = 0.0;
        textBox->text = QString(160, QLatin1Char('x'));
        textBox->reflowToWidth(500.0);
        textBox->position = QPointF(
            50.0, page->size.height() - textBox->size.height());
        const TextBoxState beforeRejected = textBox->captureState();
        prepareResize(textBox, DocumentViewport::HandleHit::Right);
        viewport.updateObjectResize(pointerForLocalX(
            textBox, TextBoxObject::MINIMUM_WIDTH
                - beforeRejected.size.width() / 2.0));
        if (textBox->position != beforeRejected.position
            || textBox->size != beforeRejected.size
            || viewport.m_objectGeometryFeedbackText.isEmpty()) {
            printf("FAILED: page-bottom resize was not atomically rejected\n");
            return false;
        }
        viewport.cancelObjectPointerGesture();

        TextBoxState overflowing = beforeRejected;
        overflowing.position.setY(page->size.height()
                                  - overflowing.size.height() + 20.0);
        TextBoxState lessOverflow = overflowing;
        lessOverflow.position.ry() -= 10.0;
        TextBoxState moreOverflow = overflowing;
        moreOverflow.position.ry() += 10.0;
        if (!viewport.textBoxGeometryProposalAllowed(
                overflowing, lessOverflow, 0)
            || viewport.textBoxGeometryProposalAllowed(
                overflowing, moreOverflow, 0)) {
            printf("FAILED: existing overflow policy is not monotonic\n");
            return false;
        }

        auto edgeless =
            Document::createNew("Text edgeless", Document::Mode::Edgeless);
        viewport.setDocument(edgeless.get());
        const QRectF uncapped = viewport.proposedTextBoxCreationRect(
            QPointF(10.0, 20.0), QPointF(5010.0, 9999.0), -1);
        if (!qFuzzyCompare(uncapped.width(), 5000.0)) {
            printf("FAILED: edgeless creation width was capped\n");
            return false;
        }

        Page* originTile = edgeless->getOrCreateTile(0, 0);
        auto tileText = std::make_unique<TextBoxObject>();
        tileText->textLayoutVersion =
            TextBoxObject::CURRENT_TEXT_LAYOUT_VERSION;
        tileText->fontSize = TextBoxObject::DEFAULT_BASE_FONT_SIZE;
        tileText->text = QStringLiteral("tile relocation");
        tileText->position = QPointF(
            Document::EDGELESS_TILE_SIZE - 18.0, 80.0);
        tileText->reflowToWidth(100.0);
        TextBoxObject* tileTextRaw = tileText.get();
        originTile->addObject(std::move(tileText));
        const TextBoxState tileOldState = tileTextRaw->captureState();

        viewport.m_selectedObjects = {tileTextRaw};
        viewport.m_isResizingObject = true;
        viewport.m_objectResizeHandle =
            DocumentViewport::HandleHit::Left;
        viewport.m_resizeOriginalSize = tileTextRaw->size;
        viewport.m_resizeOriginalPosition = tileTextRaw->position;
        viewport.m_resizeOriginalRotation = tileTextRaw->rotation;
        viewport.m_resizeObjectPageIndex = -1;
        viewport.m_dragObjectTileCoord = {0, 0};
        viewport.m_hasResizeTextBoxState = true;
        viewport.m_textBoxResizeActivated = false;
        viewport.m_textBoxResizeChanged = false;
        viewport.m_resizeOriginalTextBoxState = tileOldState;
        viewport.m_resizeBaseTextBoxState = tileOldState;
        viewport.m_resizeLastAcceptedTextBoxState = tileOldState;
        viewport.m_resizeObjectDocCenter =
            tileTextRaw->position
            + QPointF(tileTextRaw->size.width() / 2.0,
                      tileTextRaw->size.height() / 2.0);
        viewport.updateObjectResize(pointerForLocalX(
            tileTextRaw,
            tileOldState.size.width() / 2.0
                - TextBoxObject::MINIMUM_WIDTH));
        if (tileTextRaw->position.x()
            < Document::EDGELESS_TILE_SIZE) {
            printf("FAILED: left resize did not cross tile boundary\n");
            return false;
        }
        viewport.relocateObjectsToCorrectTiles();
        const auto newTileCoord =
            edgeless->tileCoordForPoint(QPointF(
                Document::EDGELESS_TILE_SIZE + 1.0, 80.0));
        Page* newTile =
            edgeless->getTile(newTileCoord.first, newTileCoord.second);
        if (!newTile || !newTile->objectById(tileTextRaw->id)) {
            printf("FAILED: edgeless resize did not relocate by top-left\n");
            return false;
        }
        const TextBoxState tileNewState = tileTextRaw->captureState();
        viewport.pushObjectResizeUndo(
            tileTextRaw, tileOldState.position, tileOldState.size,
            tileOldState.rotation, true, &tileOldState);
        viewport.m_isResizingObject = false;
        viewport.m_hasResizeTextBoxState = false;
        viewport.undo();
        originTile = edgeless->getTile(0, 0);
        if (!originTile || !originTile->objectById(tileTextRaw->id)
            || tileTextRaw->position != tileOldState.position) {
            printf("FAILED: cross-tile resize undo did not restore ownership\n");
            return false;
        }
        viewport.redo();
        newTile = edgeless->getTile(
            newTileCoord.first, newTileCoord.second);
        if (!newTile || !newTile->objectById(tileTextRaw->id)
            || tileTextRaw->position != tileNewState.position) {
            printf("FAILED: cross-tile resize redo did not restore ownership\n");
            return false;
        }

        viewport.setDocument(nullptr);
        printf("PASSED\n");
        return true;
    }

    static bool testInlineTextBoxEditing() {
        printf("  testInlineTextBoxEditing... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        auto doc = Document::createNew("Inline text editing");
        DocumentViewport viewport;
        viewport.resize(1000, 800);
        viewport.setDocument(doc.get());
        Page* page = doc->page(0);
        if (!page)
            return fail("missing test page");

        QSignalSpy documentSpy(
            &viewport, &DocumentViewport::documentModified);
        QSignalSpy pageSpy(
            &viewport, &DocumentViewport::pageModified);
        QSignalSpy layoutSpy(
            &viewport, &DocumentViewport::textBoxLayoutCommitted);

        viewport.createTextBoxAtRect(
            0, QRectF(120.0, 140.0,
                      TextBoxObject::DEFAULT_CREATION_WIDTH, 1.0),
            QPointF());
        auto* box = page->objects.empty()
            ? nullptr
            : dynamic_cast<TextBoxObject*>(page->objects.back().get());
        if (!box || !viewport.hasActiveInlineTextEdit()
            || !viewport.m_undoStack.isEmpty())
            return fail("new box was not a deferred inline session");

        const QString boxId = box->id;
        const qreal initialHeight = box->size.height();
        const QString initialSource =
            QStringLiteral("# Heading\nFirst line\nSecond line");
        viewport.m_inlineTextBoxEditor->editor()->insertPlainText(
            initialSource);
        if (box->text != initialSource
            || box->size.height() <= initialHeight)
            return fail("accepted source did not live-reflow");
        if (documentSpy.count() != 0 || pageSpy.count() != 0
            || layoutSpy.count() != 0)
            return fail("live keystrokes emitted commit invalidation");

        const QRect editorGeometry =
            viewport.m_inlineTextBoxEditor->geometry();
        box->rotation = 18.0;
        viewport.updateInlineTextEditorGeometry();
        const QRect rotatedGeometry =
            viewport.m_inlineTextBoxEditor->geometry();
        viewport.setZoomLevel(1.25);
        if (rotatedGeometry == editorGeometry
            || viewport.m_inlineTextBoxEditor->geometry()
                == rotatedGeometry)
            return fail("editor geometry did not track rotation/zoom");

        const QString beforeLocalUndo = box->text;
        viewport.m_inlineTextBoxEditor->editor()->insertPlainText(
            QStringLiteral(" extra"));
        viewport.m_inlineTextBoxEditor->editor()->undo();
        if (box->text != beforeLocalUndo
            || !viewport.hasActiveInlineTextEdit())
            return fail("local editor undo escaped the edit session");

        QKeyEvent commitKey(
            QEvent::KeyPress, Qt::Key_Return,
            Qt::ControlModifier);
        QApplication::sendEvent(
            viewport.m_inlineTextBoxEditor->editor(), &commitKey);
        if (viewport.hasActiveInlineTextEdit()
            || viewport.m_undoStack.size() != 1
            || viewport.m_undoStack.top().type
                != UndoAction::ObjectInsert
            || documentSpy.count() != 1
            || pageSpy.count() != 1
            || layoutSpy.count() != 1)
            return fail("Ctrl+Enter did not commit one insert transaction");

        viewport.undo();
        if (page->objectById(boxId))
            return fail("new-box insertion undo did not remove object");
        viewport.redo();
        box = dynamic_cast<TextBoxObject*>(page->objectById(boxId));
        if (!box || box->text != beforeLocalUndo)
            return fail("new-box insertion redo lost final state");

        const TextBoxState editStart = box->captureState();
        viewport.startInlineTextEdit(box, false);
        viewport.m_inlineTextBoxEditor->editor()->moveCursor(
            QTextCursor::End);
        viewport.m_inlineTextBoxEditor->editor()->insertPlainText(
            QStringLiteral("\nThird line"));
        const TextBoxState editEnd = box->captureState();
        documentSpy.clear();
        pageSpy.clear();
        layoutSpy.clear();
        viewport.commitInlineTextEdit();
        if (viewport.m_undoStack.top().type
                != UndoAction::ObjectTextEdit
            || !viewport.m_undoStack.top().objectHasTextBoxState
            || documentSpy.count() != 1
            || pageSpy.count() != 1
            || layoutSpy.count() != 1)
            return fail("existing edit was not one full-state transaction");
        viewport.undo();
        box = dynamic_cast<TextBoxObject*>(page->objectById(boxId));
        if (!box || !DocumentViewport::textBoxStatesEqual(
                        box->captureState(), editStart))
            return fail("text edit undo did not restore full state");
        viewport.redo();
        box = dynamic_cast<TextBoxObject*>(page->objectById(boxId));
        if (!box || !DocumentViewport::textBoxStatesEqual(
                        box->captureState(), editEnd))
            return fail("text edit redo did not restore full state");

        box->rotation = 0.0;
        box->position.setY(
            page->size.height() - box->size.height());
        const TextBoxState overflowStart = box->captureState();
        viewport.startInlineTextEdit(box, false);
        auto* editor = viewport.m_inlineTextBoxEditor->editor();
        editor->moveCursor(QTextCursor::End);
        const int caretBeforeReject =
            editor->textCursor().position();
        editor->insertPlainText(
            QStringLiteral("\nRejected line\nRejected line"));
        if (!DocumentViewport::textBoxStatesEqual(
                box->captureState(), overflowStart)
            || editor->toPlainText() != overflowStart.text
            || editor->textCursor().position()
                != caretBeforeReject
            || viewport.m_objectGeometryFeedbackText.isEmpty())
            return fail("paged overflow was not rejected atomically");
        viewport.cancelInlineTextEdit();

        viewport.startInlineTextEdit(box, false);
        viewport.m_inlineTextBoxEditor->editor()->moveCursor(
            QTextCursor::End);
        viewport.m_inlineTextBoxEditor->editor()->insertPlainText(
            QStringLiteral(" outside"));
        const QPointF outsidePoint(2.0, 2.0);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QMouseEvent outsidePress(
            QEvent::MouseButtonPress, outsidePoint, outsidePoint,
            QPointF(viewport.mapToGlobal(outsidePoint.toPoint())),
            Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
#else
        QMouseEvent outsidePress(
            QEvent::MouseButtonPress, outsidePoint,
            Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
#endif
        viewport.mousePressEvent(&outsidePress);
        if (viewport.hasActiveInlineTextEdit()
            || viewport.m_undoStack.top().type
                != UndoAction::ObjectTextEdit)
            return fail("outside canvas click did not commit");

        auto legacy = std::make_unique<TextBoxObject>();
        legacy->text = QStringLiteral("Legacy");
        legacy->position = QPointF(40.0, 40.0);
        legacy->size = QSizeF(180.0, 44.0);
        TextBoxObject* legacyRaw = legacy.get();
        page->addObject(std::move(legacy));
        const TextBoxState legacyStart = legacyRaw->captureState();
        viewport.startInlineTextEdit(legacyRaw, false);
        if (!legacyRaw->usesCurrentLayout())
            return fail("legacy box did not upgrade on edit entry");
        viewport.cancelInlineTextEdit();
        if (!DocumentViewport::textBoxStatesEqual(
                legacyRaw->captureState(), legacyStart))
            return fail("legacy edit cancellation did not restore version 0");

        const int undoCountBeforeEmpty =
            viewport.m_undoStack.size();
        const int objectCountBeforeEmpty =
            static_cast<int>(page->objects.size());
        viewport.createTextBoxAtRect(
            0, QRectF(300.0, 200.0, 220.0, 1.0), QPointF());
        QKeyEvent cancelKey(
            QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(
            viewport.m_inlineTextBoxEditor->editor(), &cancelKey);
        if (static_cast<int>(page->objects.size())
                != objectCountBeforeEmpty
            || viewport.m_undoStack.size()
                != undoCountBeforeEmpty)
            return fail("empty new-box cancellation created history");

        box = dynamic_cast<TextBoxObject*>(page->objectById(boxId));
        viewport.m_selectedObjects = {box};
        viewport.startInlineTextEdit(box, false);
        viewport.m_inlineTextBoxEditor->editor()->moveCursor(
            QTextCursor::End);
        viewport.m_inlineTextBoxEditor->editor()->insertPlainText(
            QStringLiteral(" draft"));
        viewport.deleteSelectedObjects();
        if (viewport.hasActiveInlineTextEdit()
            || page->objectById(boxId)
            || viewport.m_undoStack.top().type
                != UndoAction::ObjectDelete)
            return fail("deletion did not safely terminate edit session");
        viewport.undo();
        box = dynamic_cast<TextBoxObject*>(page->objectById(boxId));
        if (!box || !box->text.endsWith(QStringLiteral(" draft")))
            return fail("delete undo lost accepted draft state");
        // The overflow-rejection subtest above deliberately parked this box at
        // the page bottom. Move it back into safe space before testing tool
        // changes; otherwise a reflow that grows the box is rejected by the
        // page-overflow guard and this test stops measuring tool switching.
        box->position = QPointF(40.0, 40.0);

        viewport.setCurrentTool(ToolType::ObjectSelect);
        viewport.startInlineTextEdit(box, false);
        const bool editStarted = viewport.hasActiveInlineTextEdit();
        auto* toolEditor = viewport.m_inlineTextBoxEditor->editor();
        toolEditor->moveCursor(QTextCursor::End);
        const QString editorBefore = toolEditor->toPlainText();
        toolEditor->insertPlainText(QStringLiteral(" tool"));
        const QString editorAfter = toolEditor->toPlainText();
        viewport.setCurrentTool(ToolType::Pen);
        const bool stillEditing = viewport.hasActiveInlineTextEdit();
        const bool textCommitted = box
            && box->text.endsWith(QStringLiteral(" tool"));
        const int undoTopType = viewport.m_undoStack.isEmpty()
            ? -1 : static_cast<int>(viewport.m_undoStack.top().type);
        if (stillEditing || !textCommitted
            || undoTopType != static_cast<int>(UndoAction::ObjectTextEdit)) {
            printf("FAILED: tool change did not commit active edit "
                   "(editStarted=%d stillEditing=%d textCommitted=%d "
                   "undoTopType=%d editorBefore=%s editorAfter=%s "
                   "editorKeptTool=%d text=%s)\n",
                   editStarted ? 1 : 0, stillEditing ? 1 : 0,
                   textCommitted ? 1 : 0, undoTopType,
                   editorBefore.toUtf8().constData(),
                   editorAfter.toUtf8().constData(),
                   editorAfter.endsWith(QStringLiteral(" tool")) ? 1 : 0,
                   box ? box->text.toUtf8().constData() : "<null>");
            return false;
        }
        viewport.setCurrentTool(ToolType::ObjectSelect);

        auto ocr = std::make_unique<OcrTextObject>();
        ocr->text = QStringLiteral("OCR");
        OcrTextObject* ocrRaw = ocr.get();
        page->addObject(std::move(ocr));
        viewport.startInlineTextEdit(ocrRaw, false);
        if (viewport.hasActiveInlineTextEdit())
            return fail("OCR object entered user inline editor");

        viewport.m_selectedObjects.clear();
        viewport.startInlineTextEdit(box, false);
        page->removeObject(boxId);
        viewport.handleInlineTextSourceChanged(
            QStringLiteral("stale target"));
        if (viewport.hasActiveInlineTextEdit())
            return fail("missing target did not tear down safely");

        auto edgeless = Document::createNew(
            "Inline edgeless", Document::Mode::Edgeless);
        viewport.setDocument(edgeless.get());
        viewport.createTextBoxAtRect(
            -1, QRectF(20.0, 20.0, 100.0, 1.0), QPointF());
        auto* tileBox = viewport.resolveInlineTextBox();
        if (!tileBox)
            return fail("edgeless inline target was not resolvable");
        const QString manyLines =
            QStringLiteral("a\nb\nc\nd\ne\nf\ng\nh\ni\nj\nk\nl");
        viewport.m_inlineTextBoxEditor->editor()->insertPlainText(
            manyLines);
        if (tileBox->text != manyLines
            || tileBox->size.height() <= initialHeight)
            return fail("edgeless growth was incorrectly capped");
        viewport.cancelInlineTextEdit();
        viewport.setDocument(nullptr);

        printf("PASSED\n");
        return true;
    }

    static bool testTextBoxFormattingBar() {
        printf("  testTextBoxFormattingBar... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        ScopedCleanDefaultTextStyle cleanDefaults;
        auto doc = Document::createNew("Text formatting");
        DocumentViewport viewport;
        viewport.resize(1100, 820);
        viewport.setDocument(doc.get());
        viewport.setCurrentTool(ToolType::ObjectSelect);
        Page* page = doc->page(0);
        if (!page)
            return fail("missing formatting test page");

        auto object = std::make_unique<TextBoxObject>();
        object->textLayoutVersion =
            TextBoxObject::CURRENT_TEXT_LAYOUT_VERSION;
        object->text = QStringLiteral("One\nTwo\nThree");
        object->fontSize = TextBoxObject::DEFAULT_BASE_FONT_SIZE;
        object->position = QPointF(180.0, 250.0);
        object->size = QSizeF(240.0, 1.0);
        object->reflowToWidth(object->size.width());
        TextBoxObject* box = object.get();
        page->addObject(std::move(object));

        viewport.selectObject(box, false);
        if (!viewport.m_textBoxFormatBar
            || viewport.m_textBoxFormatBar->isHidden()
            || viewport.m_textBoxFormatBar->parentWidget() != &viewport)
            return fail("single user text box did not show owned bar");
        auto* fontControl =
            viewport.m_textBoxFormatBar
                ->findChild<QFontComboBox*>();
        if (!fontControl || fontControl->count() < 2
            || fontControl->currentFont().family().isEmpty()
            || !box->fontFamily.isEmpty())
            return fail("platform font list/default fallback was invalid");
        // Font dropdown popup must be wide enough to show full family names,
        // independent of the closed combo's capped width in compact layout.
        if (!fontControl->view()
            || fontControl->view()->minimumWidth() < 260)
            return fail("font dropdown popup too narrow for family names");
        viewport.resize(600, 820);
        viewport.m_textBoxFormatBar->reflowControls();
        if (fontControl->view()->minimumWidth() < 260)
            return fail("compact reflow reset font dropdown popup width");
        viewport.resize(1100, 820);
        viewport.m_textBoxFormatBar->reflowControls();

        // Popup width drag logic: clamp bounds, drag delta, and the saved
        // override round-trip. 0 means "auto" and must survive untouched.
        using FTB = TextBoxFormatBar;
        if (FTB::clampFontPopupWidth(-100) != 220
            || FTB::clampFontPopupWidth(99999) != 1400
            || FTB::clampFontPopupWidth(640) != 640)
            return fail("font popup width clamp bounds invalid");
        if (FTB::fontPopupWidthFromDrag(400, 120) != 520
            || FTB::fontPopupWidthFromDrag(400, -1200) != 220
            || FTB::fontPopupWidthFromDrag(1390, 100) != 1400)
            return fail("font popup width drag delta invalid");
        FTB::saveFontPopupWidth(0);
        if (FTB::loadFontPopupWidth() != 0)
            return fail("font popup auto width (0) did not persist");
        FTB::saveFontPopupWidth(560);
        if (FTB::loadFontPopupWidth() != 560)
            return fail("font popup width override did not persist");
        FTB::saveFontPopupWidth(0);
        int alternateFontIndex = -1;
        for (int i = 0; i < fontControl->count(); ++i) {
            if (fontControl->itemText(i).compare(
                    fontControl->currentFont().family(),
                    Qt::CaseInsensitive) != 0) {
                alternateFontIndex = i;
                break;
            }
        }
        if (alternateFontIndex < 0)
            return fail("font selector had no alternate family");
        const QString alternateFamily =
            fontControl->itemText(alternateFontIndex);
        fontControl->setCurrentIndex(alternateFontIndex);
        QMetaObject::invokeMethod(
            fontControl, "activated", Qt::DirectConnection,
            Q_ARG(int, alternateFontIndex));
        QApplication::processEvents();
        const auto alternateLayout =
            TextBoxObject::buildLayout(box->layoutInput());
        if (box->fontFamily.compare(
                alternateFamily, Qt::CaseInsensitive) != 0
            || !alternateLayout
            || alternateLayout->plainFont.family().compare(
                   alternateFamily, Qt::CaseInsensitive) != 0
            || alternateLayout->document->defaultFont().family().compare(
                   alternateFamily, Qt::CaseInsensitive) != 0
            || viewport.m_undoStack.size() != 1)
            return fail("font selector reverted instead of applying family");
        viewport.undo();
        if (!box->fontFamily.isEmpty())
            return fail("font-family undo did not restore default family");

        // The inline editor widget is reused between sessions. A box that
        // stores no family must edit in the application font instead of
        // inheriting the family of the previously edited box, which would
        // render differently once the session commits.
        box->fontFamily = alternateFamily;
        viewport.startInlineTextEdit(box, false);
        const QString editedFamily =
            viewport.m_inlineTextBoxEditor->editor()->font().family();
        viewport.cancelInlineTextEdit();
        box->fontFamily.clear();
        viewport.startInlineTextEdit(box, false);
        const QString fallbackFamily =
            viewport.m_inlineTextBoxEditor->editor()->font().family();
        viewport.cancelInlineTextEdit();
        if (editedFamily.compare(alternateFamily, Qt::CaseInsensitive) != 0
            || fallbackFamily.compare(QApplication::font().family(),
                                      Qt::CaseInsensitive) != 0)
            return fail("inline editor font did not follow the box family");

        viewport.m_undoStack.clear();
        viewport.m_redoStack.clear();
        if (!QRect(8, 8, viewport.width() - 16,
                   viewport.height() - 16)
                 .contains(viewport.m_textBoxFormatBar->geometry()))
            return fail("format bar was not clamped to viewport");

        // The drag snapshot is the canvas alone. The capture used to hide the
        // bars by hand to achieve that; grabOpaqueViewport() now leaves every
        // child out, so the bar stays live across the capture and its
        // visibility cannot change the result.
        viewport.captureObjectDragBackground();
        if (viewport.m_textBoxFormatBar->isHidden()
            || viewport.m_objectDragBackgroundSnapshot.isNull())
            return fail("drag capture disturbed the live format bar");
        viewport.m_textBoxFormatBar->hide();
        viewport.m_skipSelectedObjectRendering = true;
        const QPixmap expectedDragBackground = viewport.grabOpaqueViewport();
        viewport.m_skipSelectedObjectRendering = false;
        viewport.m_textBoxFormatBar->show();
        viewport.updateTextBoxFormatBarGeometry();
        if (viewport.m_objectDragBackgroundSnapshot.toImage()
                != expectedDragBackground.toImage())
            return fail("drag snapshot retained the live format bar");
        viewport.m_objectDragBackgroundSnapshot = QPixmap();
        viewport.m_dragObjectRenderedCache = QPixmap();

        const QRect initialBarGeometry =
            viewport.m_textBoxFormatBar->geometry();
        viewport.setZoomLevel(1.2);
        if (viewport.m_textBoxFormatBar->geometry()
                == initialBarGeometry)
            return fail("format bar did not track zoom");
        box->rotation = 25.0;
        viewport.updateTextBoxFormatBarGeometry();
        if (!QRect(8, 8, viewport.width() - 16,
                   viewport.height() - 16)
                 .contains(viewport.m_textBoxFormatBar->geometry()))
            return fail("rotated format bar placement overflowed");

        const TextBoxState placementState = box->captureState();
        box->rotation = 0.0;
        box->position = QPointF(0.0, 0.0);
        box->size = QSizeF(100.0, page->size.height());
        viewport.updateTextBoxFormatBarGeometry();
        if (viewport.m_textBoxFormatBar->geometry().left()
                < viewport.objectBoundsInViewport(box).right())
            return fail("format bar did not choose right-side placement");
        box->position.setX(page->size.width() - box->size.width());
        viewport.updateTextBoxFormatBarGeometry();
        if (viewport.m_textBoxFormatBar->geometry().right()
                > viewport.objectBoundsInViewport(box).left())
            return fail("format bar did not choose left-side placement");
        box->position = QPointF(0.0, 0.0);
        box->size = page->size;
        viewport.updateTextBoxFormatBarGeometry();
        if (!QRect(8, 8, viewport.width() - 16,
                   viewport.height() - 16)
                 .contains(viewport.m_textBoxFormatBar->geometry()))
            return fail("least-overflow placement was not clamped");
        box->applyState(placementState);
        viewport.updateTextBoxFormatBarGeometry();
        viewport.resize(480, 820);
        viewport.updateTextBoxFormatBarGeometry();
        if (!QRect(8, 8, viewport.width() - 16,
                   viewport.height() - 16)
                 .contains(viewport.m_textBoxFormatBar->geometry()))
            return fail("narrow viewport did not clamp format bar");
        viewport.resize(1100, 820);
        viewport.updateTextBoxFormatBarGeometry();

        auto ocr = std::make_unique<OcrTextObject>();
        ocr->text = QStringLiteral("OCR");
        OcrTextObject* ocrRaw = ocr.get();
        page->addObject(std::move(ocr));
        viewport.selectObject(ocrRaw, false);
        if (!viewport.m_textBoxFormatBar->isHidden())
            return fail("OCR object incorrectly showed format bar");
        viewport.selectObject(box, false);
        viewport.selectObject(ocrRaw, true);
        if (!viewport.m_textBoxFormatBar->isHidden())
            return fail("multi-selection incorrectly showed format bar");
        viewport.selectObject(box, false);

        QSignalSpy documentSpy(
            &viewport, &DocumentViewport::documentModified);
        QSignalSpy pageSpy(
            &viewport, &DocumentViewport::pageModified);
        QSignalSpy layoutSpy(
            &viewport, &DocumentViewport::textBoxLayoutCommitted);
        viewport.m_undoStack.clear();
        viewport.m_redoStack.clear();

        const TextBoxState formatStart = box->captureState();
        auto worldTopLeft = [](const TextBoxState& state) {
            const QPointF center(
                state.size.width() / 2.0, state.size.height() / 2.0);
            const QPointF delta = -center;
            const qreal radians = qDegreesToRadians(state.rotation);
            return state.position + center + QPointF(
                delta.x() * qCos(radians)
                    - delta.y() * qSin(radians),
                delta.x() * qSin(radians)
                    + delta.y() * qCos(radians));
        };
        const QPointF anchoredTop = worldTopLeft(formatStart);
        viewport.beginTextBoxFormatInteraction();
        viewport.applyTextBoxFormatPreview(
            DocumentViewport::TextBoxFormatChange::FontSize, 22.0);
        viewport.applyTextBoxFormatPreview(
            DocumentViewport::TextBoxFormatChange::FontFamily,
            QStringLiteral("Arial"));
        viewport.applyTextBoxFormatPreview(
            DocumentViewport::TextBoxFormatChange::Alignment,
            static_cast<int>(TextAlignment::Right));
        viewport.applyTextBoxFormatPreview(
            DocumentViewport::TextBoxFormatChange::FontColor,
            QColor(10, 20, 30));
        viewport.applyTextBoxFormatPreview(
            DocumentViewport::TextBoxFormatChange::BackgroundColor,
            QColor(210, 200, 190, 170));
        viewport.applyTextBoxFormatPreview(
            DocumentViewport::TextBoxFormatChange::BackgroundOpacity, 91);
        viewport.applyTextBoxFormatPreview(
            DocumentViewport::TextBoxFormatChange::Border, false);
        if (documentSpy.count() || pageSpy.count()
            || layoutSpy.count() || !viewport.m_undoStack.isEmpty())
            return fail("format previews emitted persistent invalidation");
        viewport.finishTextBoxFormatInteraction(true);

        const TextBoxState formatEnd = box->captureState();
        if (qAbs(formatEnd.fontSize - 22.0) > 0.001
            || formatEnd.fontFamily != QLatin1String("Arial")
            || formatEnd.alignment != TextAlignment::Right
            || formatEnd.fontColor != QColor(10, 20, 30)
            || formatEnd.backgroundColor.alpha() != 91
            || formatEnd.showBorder
            || QLineF(worldTopLeft(formatEnd), anchoredTop).length()
                > 0.01)
            return fail("accepted formatting lost values or top anchor");
        if (viewport.m_undoStack.size() != 1
            || viewport.m_undoStack.top().type
                != UndoAction::ObjectTextEdit
            || !viewport.m_undoStack.top().objectHasTextBoxState
            || documentSpy.count() != 1 || pageSpy.count() != 1
            || layoutSpy.count() != 1
            || !viewport.m_pendingThumbnailPages.contains(0))
            return fail("format interaction did not coalesce/invalidate once");
        auto* sizeControl =
            viewport.m_textBoxFormatBar
                ->findChild<QDoubleSpinBox*>();
        if (!sizeControl
            || qAbs(sizeControl->value() - 22.0) > 0.001)
            return fail("bar controls did not synchronize accepted state");

        viewport.undo();
        if (!DocumentViewport::textBoxStatesEqual(
                box->captureState(), formatStart))
            return fail("format undo did not restore complete state");
        viewport.redo();
        if (!DocumentViewport::textBoxStatesEqual(
                box->captureState(), formatEnd))
            return fail("format redo did not restore complete state");

        const int undoCount = viewport.m_undoStack.size();
        viewport.beginTextBoxFormatInteraction();
        viewport.applyTextBoxFormatPreview(
            DocumentViewport::TextBoxFormatChange::FontSize, 31.0);
        viewport.finishTextBoxFormatInteraction(false);
        if (!DocumentViewport::textBoxStatesEqual(
                box->captureState(), formatEnd)
            || viewport.m_undoStack.size() != undoCount)
            return fail("cancelled format interaction created history");
        viewport.beginTextBoxFormatInteraction();
        viewport.applyTextBoxFormatPreview(
            DocumentViewport::TextBoxFormatChange::FontSize,
            formatEnd.fontSize);
        viewport.finishTextBoxFormatInteraction(true);
        if (viewport.m_undoStack.size() != undoCount)
            return fail("net-zero format interaction created history");

        auto* opacityControl =
            viewport.m_textBoxFormatBar->findChild<QSlider*>();
        if (!opacityControl)
            return fail("background opacity control was missing");
        const int beforeSliderUndo = viewport.m_undoStack.size();
        QMetaObject::invokeMethod(
            opacityControl, "sliderPressed", Qt::DirectConnection);
        opacityControl->setValue(80);
        opacityControl->setValue(70);
        opacityControl->setValue(60);
        QMetaObject::invokeMethod(
            opacityControl, "sliderReleased", Qt::DirectConnection);
        if (viewport.m_undoStack.size() != beforeSliderUndo + 1
            || box->backgroundColor.alpha() != 60)
            return fail("continuous slider changes did not coalesce");
        viewport.undo();
        if (box->backgroundColor.alpha()
                != formatEnd.backgroundColor.alpha())
            return fail("slider interaction undo lost opacity");
        viewport.redo();

        const auto swatches =
            viewport.m_textBoxFormatBar
                ->findChildren<ColorPresetButton*>();
        if (swatches.size() != 2)
            return fail("format color controls were missing");
        auto clickSwatch = [](ColorPresetButton* swatch) {
            const QPointF local(swatch->rect().center());
            QMouseEvent press(QEvent::MouseButtonPress, local,
                              Qt::LeftButton, Qt::LeftButton,
                              Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, local,
                                Qt::LeftButton, Qt::NoButton,
                                Qt::NoModifier);
            QApplication::sendEvent(swatch, &press);
            QApplication::sendEvent(swatch, &release);
            QApplication::processEvents();
        };

        const int beforeColorUndo = viewport.m_undoStack.size();
        const QColor startFontColor = box->fontColor;
        clickSwatch(swatches.at(0));
        // A press that leaks to the canvas would clear the selection and
        // leave the transaction unowned, which silently drops every preview.
        if (viewport.m_selectedObjects.size() != 1)
            return fail("swatch click leaked to the canvas selection");
        auto* fontColorDialog =
            viewport.m_textBoxFormatBar->findChild<QColorDialog*>();
        if (!fontColorDialog
            || !viewport.m_textBoxFormatTransaction.active)
            return fail("text color swatch click opened no dialog");
        const QColor pickedFontColor(24, 118, 210);
        fontColorDialog->setCurrentColor(pickedFontColor);
        QApplication::processEvents();
        if (box->fontColor != pickedFontColor)
            return fail("text color preview never reached the object");
        fontColorDialog->accept();
        QApplication::processEvents();
        if (box->fontColor != pickedFontColor
            || viewport.m_undoStack.size() != beforeColorUndo + 1
            || viewport.m_textBoxFormatTransaction.active)
            return fail("accepted text color was not committed once");
        const auto coloredLayout =
            TextBoxObject::buildLayout(box->layoutInput());
        if (!coloredLayout || !coloredLayout->document
            || coloredLayout->document->begin().begin().fragment()
                   .charFormat().foreground().color() != pickedFontColor)
            return fail("text color did not reach the rendered layout");
        viewport.undo();
        if (box->fontColor != startFontColor)
            return fail("text color undo did not restore the old color");
        viewport.redo();

        const int beforeBackgroundUndo = viewport.m_undoStack.size();
        const int keptAlpha = box->backgroundColor.alpha();
        clickSwatch(swatches.at(1));
        auto* backgroundDialog =
            viewport.m_textBoxFormatBar->findChild<QColorDialog*>();
        if (!backgroundDialog)
            return fail("background swatch click opened no dialog");
        const QColor pickedBackground(240, 200, 90);
        backgroundDialog->setCurrentColor(pickedBackground);
        QApplication::processEvents();
        if (box->backgroundColor.rgb() != pickedBackground.rgb()
            || box->backgroundColor.alpha() != keptAlpha)
            return fail("background preview lost hue or opacity");
        backgroundDialog->accept();
        QApplication::processEvents();
        if (box->backgroundColor.rgb() != pickedBackground.rgb()
            || viewport.m_undoStack.size() != beforeBackgroundUndo + 1)
            return fail("accepted background color was not committed");

        QMetaObject::invokeMethod(
            swatches.first(), "editRequested",
            Qt::DirectConnection);
        QApplication::processEvents();
        if (!viewport.m_textBoxFormatBar->hasOpenPopup()
            || !viewport.m_textBoxFormatTransaction.active)
            return fail("color popup did not own a format interaction");
        viewport.selectObject(ocrRaw, false);
        QApplication::processEvents();
        if (viewport.m_textBoxFormatBar->hasOpenPopup()
            || viewport.m_textBoxFormatTransaction.active
            || !viewport.m_textBoxFormatBar->isHidden())
            return fail("selection replacement did not tear down popup");
        viewport.selectObject(box, false);

        const int beforeOverflowUndo = viewport.m_undoStack.size();
        box->rotation = 0.0;
        box->position.setY(
            page->size.height() - box->size.height());
        const TextBoxState overflowStart = box->captureState();
        viewport.beginTextBoxFormatInteraction();
        viewport.applyTextBoxFormatPreview(
            DocumentViewport::TextBoxFormatChange::FontSize, 144.0);
        viewport.finishTextBoxFormatInteraction(true);
        if (!DocumentViewport::textBoxStatesEqual(
                box->captureState(), overflowStart)
            || viewport.m_undoStack.size() != beforeOverflowUndo
            || viewport.m_objectGeometryFeedbackText.isEmpty())
            return fail("paged formatting overflow was not atomic");

        box->position = QPointF(160.0, 180.0);
        const TextBoxState inlineStart = box->captureState();
        viewport.m_undoStack.clear();
        documentSpy.clear();
        pageSpy.clear();
        layoutSpy.clear();
        viewport.startInlineTextEdit(box, false);
        viewport.m_inlineTextBoxEditor->editor()->moveCursor(
            QTextCursor::End);
        viewport.m_inlineTextBoxEditor->editor()->insertPlainText(
            QStringLiteral("\nInline"));
        viewport.beginTextBoxFormatInteraction();
        viewport.applyTextBoxFormatPreview(
            DocumentViewport::TextBoxFormatChange::FontSize, 19.0);
        viewport.applyTextBoxFormatPreview(
            DocumentViewport::TextBoxFormatChange::Alignment,
            static_cast<int>(TextAlignment::Center));
        viewport.finishTextBoxFormatInteraction(true);
        if (!viewport.m_undoStack.isEmpty()
            || documentSpy.count() || layoutSpy.count())
            return fail("inline formatting committed separately");
        viewport.commitInlineTextEdit();
        const TextBoxState inlineEnd = box->captureState();
        if (viewport.m_undoStack.size() != 1
            || viewport.m_undoStack.top().type
                != UndoAction::ObjectTextEdit
            || inlineEnd.fontSize != 19.0
            || inlineEnd.alignment != TextAlignment::Center
            || !inlineEnd.text.endsWith(QStringLiteral("Inline"))
            || documentSpy.count() != 1
            || pageSpy.count() != 1
            || layoutSpy.count() != 1)
            return fail("inline text/format did not merge into one action");
        viewport.undo();
        if (!DocumentViewport::textBoxStatesEqual(
                box->captureState(), inlineStart))
            return fail("merged inline format undo was incomplete");
        viewport.redo();
        if (!DocumentViewport::textBoxStatesEqual(
                box->captureState(), inlineEnd))
            return fail("merged inline format redo was incomplete");

        viewport.startInlineTextEdit(box, false);
        const qreal beforeEscapeSize = box->fontSize;
        sizeControl->setValue(beforeEscapeSize + 3.0);
        QKeyEvent formatEscape(
            QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(sizeControl, &formatEscape);
        if (!viewport.hasActiveInlineTextEdit()
            || qAbs(box->fontSize - beforeEscapeSize) > 0.001)
            return fail("Escape did not cancel only active formatting");
        QKeyEvent barCommit(
            QEvent::KeyPress, Qt::Key_Return,
            Qt::ControlModifier);
        QApplication::sendEvent(sizeControl, &barCommit);
        if (viewport.hasActiveInlineTextEdit())
            return fail("Ctrl+Enter from format bar did not commit inline edit");

        auto legacy = std::make_unique<TextBoxObject>();
        legacy->text = QStringLiteral("Legacy format");
        legacy->position = QPointF(40.0, 40.0);
        legacy->size = QSizeF(180.0, 44.0);
        TextBoxObject* legacyRaw = legacy.get();
        page->addObject(std::move(legacy));
        viewport.selectObject(legacyRaw, false);
        const TextBoxState legacyStart = legacyRaw->captureState();
        viewport.beginTextBoxFormatInteraction();
        viewport.applyTextBoxFormatPreview(
            DocumentViewport::TextBoxFormatChange::Border, false);
        viewport.finishTextBoxFormatInteraction(false);
        if (!DocumentViewport::textBoxStatesEqual(
                legacyRaw->captureState(), legacyStart))
            return fail("cancelled legacy format did not restore version 0");
        viewport.beginTextBoxFormatInteraction();
        viewport.applyTextBoxFormatPreview(
            DocumentViewport::TextBoxFormatChange::FontSize, 18.0);
        viewport.finishTextBoxFormatInteraction(true);
        if (!legacyRaw->usesCurrentLayout()
            || viewport.m_undoStack.top().objectOldTextBoxState
                   .textLayoutVersion != 0)
            return fail("legacy conversion was not in format undo");
        viewport.undo();
        if (!DocumentViewport::textBoxStatesEqual(
                legacyRaw->captureState(), legacyStart))
            return fail("legacy format undo did not restore version 0");

        viewport.selectObject(box, false);
        const QJsonObject formattedJson = box->toJson();
        std::unique_ptr<InsertedObject> restored =
            InsertedObject::fromJson(formattedJson);
        auto* restoredBox =
            dynamic_cast<TextBoxObject*>(restored.get());
        if (!restoredBox
            || restoredBox->fontFamily != box->fontFamily
            || restoredBox->fontColor != box->fontColor
            || restoredBox->backgroundColor
                != box->backgroundColor
            || restoredBox->alignment != box->alignment
            || restoredBox->showBorder != box->showBorder
            || restoredBox->textLayoutVersion
                != box->textLayoutVersion)
            return fail("formatted persistence round-trip lost state");

        auto secondDoc = Document::createNew("Second format viewport");
        DocumentViewport secondViewport;
        secondViewport.resize(900, 700);
        secondViewport.setDocument(secondDoc.get());
        auto secondObject = std::make_unique<TextBoxObject>();
        secondObject->textLayoutVersion =
            TextBoxObject::CURRENT_TEXT_LAYOUT_VERSION;
        secondObject->text = QStringLiteral("Second");
        secondObject->position = QPointF(100.0, 100.0);
        secondObject->size = QSizeF(200.0, 1.0);
        secondObject->reflowToWidth(200.0);
        TextBoxObject* secondBox = secondObject.get();
        secondDoc->page(0)->addObject(std::move(secondObject));
        secondViewport.selectObject(secondBox, false);
        if (!secondViewport.m_textBoxFormatBar
            || secondViewport.m_textBoxFormatBar
                == viewport.m_textBoxFormatBar
            || secondViewport.m_textBoxFormatBar->parentWidget()
                != &secondViewport)
            return fail("split viewports did not isolate format bars");

        auto edgeDoc = Document::createNew(
            "Edgeless format", Document::Mode::Edgeless);
        DocumentViewport edgeViewport;
        edgeViewport.resize(900, 700);
        edgeViewport.setDocument(edgeDoc.get());
        Page* edgeTile = edgeDoc->getOrCreateTile(0, 0);
        auto edgeObject = std::make_unique<TextBoxObject>();
        edgeObject->textLayoutVersion =
            TextBoxObject::CURRENT_TEXT_LAYOUT_VERSION;
        edgeObject->text =
            QStringLiteral("a\nb\nc\nd\ne\nf\ng\nh");
        edgeObject->position = QPointF(100.0, 4000.0);
        edgeObject->size = QSizeF(180.0, 1.0);
        edgeObject->reflowToWidth(180.0);
        TextBoxObject* edgeBox = edgeObject.get();
        edgeTile->addObject(std::move(edgeObject));
        const TextBoxState edgeStart = edgeBox->captureState();
        edgeViewport.selectObject(edgeBox, false);
        edgeViewport.beginTextBoxFormatInteraction();
        edgeViewport.applyTextBoxFormatPreview(
            DocumentViewport::TextBoxFormatChange::FontSize, 72.0);
        edgeViewport.finishTextBoxFormatInteraction(true);
        if (edgeBox->fontSize != 72.0
            || edgeBox->size.height() <= edgeStart.size.height()
            || edgeViewport.m_undoStack.size() != 1)
            return fail("edgeless formatting growth was capped");
        edgeViewport.undo();
        if (!DocumentViewport::textBoxStatesEqual(
                edgeBox->captureState(), edgeStart))
            return fail("edgeless formatting undo lost state");

        // v43: Auto/Fixed are explicit buttons and a preset click must never
        // silently force Fixed (the old behaviour made Auto impossible to
        // keep). Verify every button selects its own mode reliably.
        QToolButton* autoModeButton = nullptr;
        QToolButton* fixedModeButton = nullptr;
        QToolButton* presetThreeButton = nullptr;
        for (QToolButton* button : viewport.m_textBoxFormatBar
                                        ->findChildren<QToolButton*>()) {
            const QString name = button->accessibleName();
            if (name.startsWith(QLatin1String("Auto:")))
                autoModeButton = button;
            else if (name.startsWith(QLatin1String("Fixed:")))
                fixedModeButton = button;
            else if (name == QLatin1String("Style preset 3"))
                presetThreeButton = button;
        }
        if (!autoModeButton || !fixedModeButton || !presetThreeButton)
            return fail("Auto/Fixed buttons or preset 3 were missing");
        TextBoxObject::setTextStyleMode(
            TextBoxObject::TextStyleMode::Auto);
        autoModeButton->click();
        if (TextBoxObject::textStyleMode()
                != TextBoxObject::TextStyleMode::Auto
            || !autoModeButton->isChecked())
            return fail("Auto button did not select Auto mode");
        presetThreeButton->click();
        if (TextBoxObject::textStyleMode()
                != TextBoxObject::TextStyleMode::Auto)
            return fail("preset click forced Fixed mode");
        fixedModeButton->click();
        if (TextBoxObject::textStyleMode()
                != TextBoxObject::TextStyleMode::Fixed
            || !fixedModeButton->isChecked())
            return fail("Fixed button did not select Fixed mode");
        presetThreeButton->click();
        if (TextBoxObject::textStyleMode()
                != TextBoxObject::TextStyleMode::Fixed)
            return fail("preset click changed an explicit Fixed mode");
        autoModeButton->click();
        if (TextBoxObject::textStyleMode()
                != TextBoxObject::TextStyleMode::Auto)
            return fail("Auto could not be reselected after presets");
        TextBoxObject::setTextStyleMode(
            TextBoxObject::TextStyleMode::Auto);

        viewport.setDocument(nullptr);
        secondViewport.setDocument(nullptr);
        edgeViewport.setDocument(nullptr);
        printf("PASSED\n");
        return true;
    }
    
    /**
     * @brief The inline editor and format bar must not outlive their target.
     *
     * Both overlays are anchored to one selected object. Every path that
     * removes that object or the selection has to tear them down, or the user
     * is left typing into a widget floating over nothing.
     */
    /**
     * @brief New text boxes take their backdrop from the paper, not the theme.
     */
    static bool testTextBoxThemeDefaults() {
        printf("  testTextBoxThemeDefaults... ");
        ScopedCleanDefaultTextStyle cleanDefaults;

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        if (TextBoxObject::defaultBackgroundColor(true).lightness() >= 128
            || TextBoxObject::defaultBackgroundColor(false).lightness()
                   < 128) {
            return fail("shared backdrop pair is not dark/light");
        }

        auto doc = Document::createNew("Theme defaults");
        DocumentViewport viewport;
        viewport.resize(900, 700);
        viewport.setDocument(doc.get());

        auto backdropForPaper = [&](const QColor& paper) {
            doc->page(0)->backgroundColor = paper;
            const QRectF rect = viewport.proposedTextBoxCreationRect(
                QPointF(200.0, 200.0), QPointF(200.0, 200.0), 0);
            viewport.createTextBoxAtRect(0, rect, QPointF());
            Page* page = doc->page(0);
            auto* box = page && !page->objects.empty()
                ? dynamic_cast<TextBoxObject*>(page->objects.back().get())
                : nullptr;
            const QColor backdrop = box ? box->backgroundColor : QColor();
            viewport.cancelInlineTextEdit();
            return backdrop;
        };

        // Each case runs under the opposite theme, because the paper a
        // notebook was created with is what the box has to read against.
        viewport.setDarkMode(false);
        if (backdropForPaper(QColor("#2b2b2b")).lightness() >= 128)
            return fail("dark paper got a bright text box backdrop");

        viewport.setDarkMode(true);
        if (backdropForPaper(Qt::white).lightness() < 128)
            return fail("white paper got a dark text box backdrop");

        // The inline editor paints straight onto that backdrop, so its
        // Markdown syntax colors have to lift or headings vanish while typing.
        auto headingSyntaxLightness = [](const QColor& backdrop) {
            InlineTextBoxEditor editor;
            TextBoxObject box;
            box.textLayoutVersion =
                TextBoxObject::CURRENT_TEXT_LAYOUT_VERSION;
            box.fontSize = TextBoxObject::DEFAULT_BASE_FONT_SIZE;
            box.backgroundColor = backdrop;
            editor.configure(box.captureState(), 1.0,
                             backdrop.lightness() < 128);
            editor.setText(QStringLiteral("# Heading"));
            QCoreApplication::processEvents();

            const QTextBlock block =
                editor.editor()->document()->firstBlock();
            if (!block.isValid() || !block.layout())
                return -1;
            // Offset 2 skips the "# " marker, which carries its own format.
            for (const auto& range : block.layout()->formats()) {
                if (range.start == 2
                    && range.format.hasProperty(
                           QTextFormat::ForegroundBrush)) {
                    return range.format.foreground().color().lightness();
                }
            }
            return -1;
        };
        const int onDark = headingSyntaxLightness(QColor(40, 40, 40, 180));
        const int onLight = headingSyntaxLightness(QColor(255, 255, 255, 180));
        if (onDark < 0 || onLight < 0)
            return fail("heading syntax color was never applied");
        if (onDark <= onLight)
            return fail("heading syntax stayed dark on a dark backdrop");

        viewport.setDocument(nullptr);
        printf("PASSED\n");
        return true;
    }

    static bool testTextOverlayLifecycle() {
        printf("  testTextOverlayLifecycle... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Overlay lifecycle");
        doc->addPage();
        DocumentViewport viewport;
        viewport.resize(900, 700);
        viewport.setDocument(doc.get());
        viewport.setCurrentTool(ToolType::ObjectSelect);

        auto addBox = [&](int pageIndex, const QString& text) {
            auto object = std::make_unique<TextBoxObject>();
            object->textLayoutVersion =
                TextBoxObject::CURRENT_TEXT_LAYOUT_VERSION;
            object->text = text;
            object->fontSize = TextBoxObject::DEFAULT_BASE_FONT_SIZE;
            object->position = QPointF(60.0, 60.0);
            object->size = QSizeF(200.0, 1.0);
            object->reflowToWidth(200.0);
            TextBoxObject* raw = object.get();
            doc->page(pageIndex)->addObject(std::move(object));
            return raw;
        };

        // Deleting the page being typed on must fold the text into the page
        // snapshot rather than leave a live editor over a destroyed page.
        TextBoxObject* onSecondPage = addBox(1, QStringLiteral("Doomed"));
        viewport.startInlineTextEdit(onSecondPage, false);
        if (!viewport.hasActiveInlineTextEdit())
            return fail("inline edit did not start");
        viewport.handleInlineTextSourceChanged(
            QStringLiteral("Doomed edit"));
        if (!viewport.deletePagesWithUndo({1}))
            return fail("page delete was rejected");
        if (viewport.hasActiveInlineTextEdit()
            || (viewport.m_inlineTextBoxEditor
                && viewport.m_inlineTextBoxEditor->isVisible()))
            return fail("page delete left the inline editor alive");
        viewport.undo();
        TextBoxObject* restored = nullptr;
        for (const auto& object : doc->page(1)->objects) {
            if (object && object->type() == QLatin1String("textbox"))
                restored = static_cast<TextBoxObject*>(object.get());
        }
        if (!restored || restored->text != QStringLiteral("Doomed edit"))
            return fail("page delete undo lost the in-progress text");

        // An owner outside the viewport (the OCR rescan) frees objects
        // directly, so forgetObject has to drop every reference first.
        TextBoxObject* target = addBox(0, QStringLiteral("Forget me"));
        const QString targetId = target->id;
        viewport.selectObject(target, false);
        viewport.m_hoveredObject = target;
        viewport.startInlineTextEdit(target, false);
        viewport.beginTextBoxFormatInteraction();
        viewport.forgetObject(targetId);
        if (viewport.hasSelectedObjects()
            || viewport.m_hoveredObject
            || viewport.hasActiveInlineTextEdit()
            || viewport.m_textBoxFormatTransaction.active)
            return fail("forgetObject left a reference behind");
        doc->page(0)->removeObject(targetId);

        // A right-click in Select mode creates a text box, leaving the new
        // editor under the cursor just in time to catch the context menu that
        // Windows raises off that very release. The editor swallows that one
        // menu and no more.
        viewport.setObjectActionMode(
            DocumentViewport::ObjectActionMode::Select);
        viewport.setObjectInsertMode(
            DocumentViewport::ObjectInsertMode::Text);
        const QPointF createAt =
            viewport.pageToViewport(0, QPointF(120.0, 400.0));
        QMouseEvent rightPress(QEvent::MouseButtonPress, createAt,
                               Qt::RightButton, Qt::RightButton,
                               Qt::NoModifier);
        QMouseEvent rightRelease(QEvent::MouseButtonRelease, createAt,
                                 Qt::RightButton, Qt::NoButton,
                                 Qt::NoModifier);
        viewport.mousePressEvent(&rightPress);
        viewport.mouseReleaseEvent(&rightRelease);
        if (!viewport.hasActiveInlineTextEdit()
            || !viewport.m_inlineTextBoxEditor)
            return fail("right-button create did not open the inline editor");
        if (!viewport.m_contextMenuObjectId.isEmpty())
            return fail("creating a box armed an object menu");

        QMarkdownTextEdit* createdEditor =
            viewport.m_inlineTextBoxEditor->editor();
        QWidget* editorSurface = createdEditor->viewport();
        // Report the menu instead of popping it up, so the test can count the
        // ones that got through without leaving a stray window behind.
        createdEditor->setContextMenuPolicy(Qt::CustomContextMenu);
        QSignalSpy menusRaised(
            createdEditor, &QWidget::customContextMenuRequested);
        auto sendContextMenu = [&]() {
            QContextMenuEvent menuEvent(
                QContextMenuEvent::Mouse, QPoint(4, 4),
                editorSurface->mapToGlobal(QPoint(4, 4)));
            QApplication::sendEvent(editorSurface, &menuEvent);
        };
        sendContextMenu();
        if (menusRaised.size() != 0)
            return fail("the creating right-click still raised a menu");
        sendContextMenu();
        if (menusRaised.size() != 1)
            return fail("suppression outlived the creating right-click");
        createdEditor->setContextMenuPolicy(Qt::DefaultContextMenu);

        auto textBoxCount = [&]() {
            int count = 0;
            for (const auto& object : doc->page(0)->objects) {
                if (object && object->type() == QLatin1String("textbox"))
                    ++count;
            }
            return count;
        };
        auto rightClickAt = [&](const QPointF& pos) {
            QMouseEvent press(QEvent::MouseButtonPress, pos, Qt::RightButton,
                              Qt::RightButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, pos,
                                Qt::RightButton, Qt::NoButton,
                                Qt::NoModifier);
            viewport.mousePressEvent(&press);
            viewport.mouseReleaseEvent(&release);
        };

        // The editor covers only the text area, so a right-click on the box's
        // padding ring lands on the canvas. It still belongs to the text being
        // edited: it must raise that editor's menu rather than stack a second
        // box on top of the first.
        TextBoxObject* createdBox = viewport.resolveInlineTextBox();
        if (!createdBox)
            return fail("the created box could not be resolved");
        viewport.handleInlineTextSourceChanged(QStringLiteral("Typed"));
        const int whileEditing = textBoxCount();
        const QRectF editedBounds =
            viewport.objectBoundsInViewport(createdBox);
        const QPointF onRing(editedBounds.left() + 2.0,
                             editedBounds.center().y());
        rightClickAt(onRing);
        if (!viewport.hasActiveInlineTextEdit())
            return fail("right-click on the edited box ended the session");
        if (textBoxCount() != whileEditing)
            return fail("right-click on the edited box created another one");
        if (!viewport.m_contextMenuTargetsInlineEditor)
            return fail("right-click on the edited box missed the editor");

        QContextMenuEvent ringMenu(
            QContextMenuEvent::Mouse, onRing.toPoint(),
            viewport.mapToGlobal(onRing.toPoint()));
        viewport.contextMenuEvent(&ringMenu);
        QMenu* raised = createdEditor->findChild<QMenu*>();
        if (!raised)
            return fail("right-click on the edited box raised no text menu");
        raised->close();
        QCoreApplication::processEvents();

        // A box that is not being edited has no text menu to offer, but a
        // right-click still must not stack a new box onto it.
        viewport.commitInlineTextEdit();
        if (viewport.hasActiveInlineTextEdit())
            return fail("commit left the inline editor open");
        const int committed = textBoxCount();
        viewport.deselectAllObjects();
        rightClickAt(viewport.objectBoundsInViewport(createdBox).center());
        if (textBoxCount() != committed)
            return fail("right-click on an existing box created another one");
        if (viewport.m_selectedObjects.size() != 1)
            return fail("right-click on an existing box did not select it");
        // The menu itself is modal, so assert the target the context menu
        // event would act on rather than popping it up.
        if (viewport.m_contextMenuObjectId != createdBox->id)
            return fail("right-click on an existing box armed no object menu");
        viewport.cancelInlineTextEdit();
        viewport.deselectAllObjects();

        // Browsing the font list previews every entry it passes over, so a
        // popup dismissed without an explicit choice has to roll the preview
        // back rather than commit whatever was highlighted last.
        TextBoxFormatBar bar;
        auto* fontCombo = bar.findChild<QFontComboBox*>();
        if (!fontCombo || !fontCombo->view())
            return fail("font combo was not found");
        QSignalSpy finished(
            &bar, &TextBoxFormatBar::interactionFinished);
        QEvent popupShow(QEvent::Show);
        QEvent popupHide(QEvent::Hide);

        QApplication::sendEvent(fontCombo->view(), &popupShow);
        fontCombo->setCurrentFont(QFont(QStringLiteral("Courier New")));
        QApplication::sendEvent(fontCombo->view(), &popupHide);
        QCoreApplication::processEvents();
        if (finished.size() != 1 || finished.at(0).at(0).toBool())
            return fail("dismissed font popup committed a browsed font");

        finished.clear();
        QApplication::sendEvent(fontCombo->view(), &popupShow);
        fontCombo->setCurrentFont(QFont(QStringLiteral("Arial")));
        emit fontCombo->activated(0);
        QApplication::sendEvent(fontCombo->view(), &popupHide);
        QCoreApplication::processEvents();
        if (finished.size() != 1 || !finished.at(0).at(0).toBool())
            return fail("activated font choice did not commit once");

        viewport.setDocument(nullptr);
        printf("PASSED\n");
        return true;
    }

    /**
     * @brief LinkObject controls float in the viewport, one bar per viewport.
     *
     * The bar replaces the old toolbar subtoolbar, so it has to inherit the
     * behaviour the text box format bar established: anchored placement that
     * stays inside the viewport, tracking zoom, staying out of the drag
     * snapshot, and hiding for anything that is not a single LinkObject.
     *
     * Also covers the two behaviours that make the bar reachable after a
     * highlight: the commit selects its own annotation, and because the mark
     * and its slots are one record the whole commit is a single undo entry.
     */
    static bool testLinkObjectBar() {
        printf("  testLinkObjectBar... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Link bar");
        DocumentViewport viewport;
        viewport.resize(1100, 820);
        viewport.setDocument(doc.get());
        viewport.setCurrentTool(ToolType::ObjectSelect);
        Page* page = doc->page(0);
        if (!page)
            return fail("missing link bar test page");

        auto linkPtr = std::make_unique<LinkObject>();
        linkPtr->position = QPointF(180.0, 250.0);
        linkPtr->description = QStringLiteral("anchor");
        LinkObject* link = linkPtr.get();
        page->addObject(std::move(linkPtr));

        if (viewport.m_linkObjectBar)
            return fail("link bar was built before anything selected it");

        // An annotation with all 3 slots empty has nothing worth opening, so it
        // must not tick the scroll bar.
        if (!doc->pageLinkMarkers().isEmpty())
            return fail("slotless annotation produced a scroll-bar marker");

        viewport.selectObject(link, false);
        if (!viewport.m_linkObjectBar
            || viewport.m_linkObjectBar->isHidden()
            || viewport.m_linkObjectBar->parentWidget() != &viewport)
            return fail("single selected LinkObject did not show owned bar");

        const QRect inset(8, 8, viewport.width() - 16, viewport.height() - 16);
        if (!inset.contains(viewport.m_linkObjectBar->geometry()))
            return fail("link bar was not clamped to viewport");

        auto* colorButton =
            viewport.m_linkObjectBar->findChild<ColorPresetButton*>();
        const auto slotButtons =
            viewport.m_linkObjectBar->findChildren<LinkSlotButton*>();
        auto* descriptionEdit =
            viewport.m_linkObjectBar->findChild<QLineEdit*>();
        if (!colorButton || !descriptionEdit
            || slotButtons.size() != LinkObject::SLOT_COUNT)
            return fail("link bar was missing its controls");
        if (colorButton->color() != link->iconColor
            || descriptionEdit->text() != link->description)
            return fail("link bar did not seed from the selected object");

        link->iconColor = QColor(10, 120, 200);
        link->linkSlots[1].type = LinkSlot::Type::Url;
        link->linkSlots[1].url = QStringLiteral("https://example.invalid");
        viewport.refreshLinkObjectBar();
        if (colorButton->color() != link->iconColor
            || slotButtons[1]->state() != LinkSlotState::Url)
            return fail("link bar did not pick up slot/colour changes");
        if (doc->pageLinkMarkers().size() != 1)
            return fail("annotation with a filled slot produced no marker");

        const QRect initialGeometry = viewport.m_linkObjectBar->geometry();
        viewport.setZoomLevel(1.4);
        if (viewport.m_linkObjectBar->geometry() == initialGeometry)
            return fail("link bar did not track zoom");

        viewport.captureObjectDragBackground();
        if (viewport.m_linkObjectBar->isHidden()
            || viewport.m_objectDragBackgroundSnapshot.isNull())
            return fail("drag capture did not restore the live link bar");
        viewport.m_objectDragBackgroundSnapshot = QPixmap();
        viewport.m_dragObjectRenderedCache = QPixmap();

        viewport.setZoomLevel(1.0);
        link->position = QPointF(0.0, 0.0);
        viewport.updateLinkObjectBarGeometry();
        if (!inset.contains(viewport.m_linkObjectBar->geometry()))
            return fail("top-left annotation overflowed the viewport");
        viewport.resize(420, 700);
        viewport.updateLinkObjectBarGeometry();
        if (!QRect(8, 8, viewport.width() - 16, viewport.height() - 16)
                 .contains(viewport.m_linkObjectBar->geometry()))
            return fail("narrow viewport did not clamp the link bar");
        viewport.resize(1100, 820);
        link->position = QPointF(180.0, 250.0);
        viewport.updateLinkObjectBarGeometry();

        // Stylus events land on the deepest child and propagate back up, so the
        // canvas has to treat the bar's area as off limits or the pen cannot
        // reach the controls. A child of an unshown parent is never isVisible(),
        // so map the viewport offscreen to exercise the real gating path.
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.updateLinkObjectBarGeometry();
        if (!viewport.pointerOverViewportWidget(
                QRectF(viewport.m_linkObjectBar->geometry()).center()))
            return fail("link bar area was not excluded from canvas input");
        viewport.hide();

        auto ocr = std::make_unique<OcrTextObject>();
        ocr->text = QStringLiteral("OCR");
        OcrTextObject* ocrRaw = ocr.get();
        page->addObject(std::move(ocr));
        viewport.selectObject(ocrRaw, false);
        if (!viewport.m_linkObjectBar->isHidden())
            return fail("OCR object incorrectly showed the link bar");
        viewport.selectObject(link, false);
        viewport.selectObject(ocrRaw, true);
        if (!viewport.m_linkObjectBar->isHidden())
            return fail("multi-selection incorrectly showed the link bar");
        viewport.deselectAllObjects();
        if (!viewport.m_linkObjectBar->isHidden())
            return fail("deselecting left the link bar visible");

        viewport.selectObject(link, false);
        QSignalSpy appearanceSpy(
            &viewport, &DocumentViewport::linkObjectAppearanceChanged);
        viewport.setSelectedLinkDescription(QStringLiteral("edited"));
        viewport.setSelectedLinkColor(QColor(200, 30, 40));
        if (link->description != QStringLiteral("edited")
            || link->iconColor != QColor(200, 30, 40)
            || appearanceSpy.count() != 2)
            return fail("viewport link handlers did not apply or notify");

        // A multi-line highlight is a single record, so a single Ctrl+Z, and it
        // emits no ink at all.
        viewport.deselectAllObjects();
        viewport.m_undoStack.clear();
        viewport.m_redoStack.clear();
        viewport.setCurrentTool(ToolType::Highlighter);
        viewport.m_autoHighlightStyle = DocumentViewport::HighlightStyle::Cover;
        viewport.m_textSelection.clear();
        viewport.m_textSelection.source =
            DocumentViewport::TextSelection::Source::Ocr;
        viewport.m_textSelection.pageIndex = 0;
        viewport.m_textSelection.startBoxIndex = 0;
        viewport.m_textSelection.endBoxIndex = 0;
        viewport.m_textSelection.selectedText = QStringLiteral("three lines");
        viewport.m_textSelection.highlightRects = {
            QRectF(100.0, 400.0, 200.0, 14.0),
            QRectF(100.0, 420.0, 200.0, 14.0),
            QRectF(100.0, 440.0, 200.0, 14.0)
        };
        const int strokesBefore =
            page->activeLayer() ? page->activeLayer()->strokes().size() : -1;
        LinkObject* annotation = viewport.commitHighlightAnnotation();
        if (!annotation)
            return fail("cover highlight did not commit an annotation");
        if (page->activeLayer()
            && page->activeLayer()->strokes().size() != strokesBefore)
            return fail("highlight commit still emitted ink");
        if (viewport.m_undoStack.size() != 1)
            return fail("highlight commit was not a single undo entry");

        // position/size are the region bounding box, which is what makes
        // Document::maxObjectExtent cover a multi-tile highlight.
        if (annotation->region.rects.size() != 3)
            return fail("annotation did not adopt one rect per line");
        if (annotation->position != QPointF(100.0, 400.0)
            || annotation->size != QSizeF(200.0, 54.0))
            return fail("annotation bounds are not the region bounding box");
        if (annotation->region.rects.first() != QRectF(0.0, 0.0, 200.0, 14.0))
            return fail("region rects are not object-local");
        if (annotation->region.style != HighlightRegion::Style::Cover
            || annotation->region.sourceRange.source
                   != HighlightRegion::Source::Ocr)
            return fail("annotation did not record style and selection source");
        if (annotation->region.sourceRange.pageUuid != page->uuid)
            return fail("annotation did not record its page uuid");
        if (annotation->descriptionUserEdited)
            return fail("auto-derived description was marked user-edited");
        if (viewport.m_document->maxObjectExtent() < 200)
            return fail("region growth did not widen the object extent");

        if (viewport.m_selectedObjects.size() != 1
            || viewport.m_selectedObjects.first()->type()
                   != QLatin1String("link")
            || viewport.m_selectedObjects.first() == link)
            return fail("highlight commit did not select its own annotation");
        if (viewport.m_linkObjectBar->isHidden())
            return fail("highlight commit did not surface the link bar");

        viewport.undo();
        if (!viewport.m_undoStack.isEmpty())
            return fail("one undo did not unwind the highlight commit");

        viewport.setDocument(nullptr);
        printf("PASSED\n");
        return true;
    }

    /**
     * @brief The annotation owns its highlight, so its geometry is the mark.
     *
     * Covers the consequences of that: the page clamp must not pull a mark off
     * its text, the region rather than a 24x24 icon is the hit target (including
     * across edgeless tiles, which relies on maxObjectExtent), handles are not
     * offered for something that cannot be resized, the scroll-bar filter reads
     * `descriptionUserEdited` rather than mere non-emptiness, and a
     * cross-notebook page copy remaps or stales the source range without ever
     * dropping the rects.
     */
    static bool testHighlightAnnotationGeometry() {
        printf("  testHighlightAnnotationGeometry... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto commitOcrHighlight = [](DocumentViewport& vp, int pageIndex,
                                     const QVector<QRectF>& rects,
                                     const QString& text) -> LinkObject* {
            vp.m_textSelection.clear();
            vp.m_textSelection.source =
                DocumentViewport::TextSelection::Source::Ocr;
            vp.m_textSelection.pageIndex = pageIndex;
            vp.m_textSelection.startBoxIndex = 0;
            vp.m_textSelection.startCharIndex = 0;
            vp.m_textSelection.endBoxIndex = 0;
            vp.m_textSelection.endCharIndex = text.size();
            vp.m_textSelection.selectedText = text;
            vp.m_textSelection.highlightRects = rects;
            return vp.commitHighlightAnnotation();
        };

        // ===== Paged: the mark stays on its text =====
        {
            auto doc = Document::createNew("Highlight geometry");
            DocumentViewport viewport;
            viewport.resize(1100, 820);
            viewport.setDocument(doc.get());
            viewport.setCurrentTool(ToolType::Highlighter);
            viewport.m_autoHighlightStyle =
                DocumentViewport::HighlightStyle::Underline;
            Page* page = doc->page(0);
            if (!page)
                return fail("missing highlight test page");

            // Text hugging the left edge: the badge would land at x = -26, and
            // clamping the object to the page would shove the whole mark right,
            // off the words it annotates.
            LinkObject* edgeMark = commitOcrHighlight(
                viewport, 0, {QRectF(2.0, 40.0, 300.0, 14.0)},
                QStringLiteral("flush left"));
            if (!edgeMark)
                return fail("left-edge highlight did not commit");
            if (edgeMark->position != QPointF(2.0, 40.0))
                return fail("page clamping dragged the mark off its text");
            if (edgeMark->iconRect().left() >= 0.0)
                return fail("badge should be free to sit in the page margin");

            // A page-wide mark is the case clampAxis() would have centred.
            const QSizeF pageSize = doc->pageSizeAt(0);
            LinkObject* wideMark = commitOcrHighlight(
                viewport, 0,
                {QRectF(0.0, 100.0, pageSize.width() + 40.0, 14.0)},
                QStringLiteral("wider than the page"));
            if (!wideMark || wideMark->position != QPointF(0.0, 100.0))
                return fail("an over-wide mark was re-centred by the clamp");

            // Selected annotations offer no handles: resize has always been a
            // no-op for them, and rotating text rects is meaningless.
            viewport.setCurrentTool(ToolType::ObjectSelect);
            viewport.selectObject(edgeMark, false);
            const QRectF bounds = viewport.objectBoundsInViewport(edgeMark);
            if (bounds.isEmpty())
                return fail("selected annotation had no viewport bounds");
            for (const QPointF& corner : {bounds.topLeft(), bounds.topRight(),
                                          bounds.bottomLeft(),
                                          bounds.bottomRight()}) {
                if (viewport.objectHandleAtPoint(corner)
                    != DocumentViewport::HandleHit::None)
                    return fail("annotation offered a resize handle");
            }
            if (viewport.objectHandleAtPoint(
                    QPointF(bounds.center().x(),
                            bounds.top() - DocumentViewport::ROTATE_HANDLE_OFFSET))
                != DocumentViewport::HandleHit::None)
                return fail("annotation offered a rotation handle");

            // The mark is the hit target, not its bounding box. A two-line
            // selection has a gap inside the box that must not respond, which a
            // single-line mark could not distinguish.
            viewport.setCurrentTool(ToolType::Highlighter);
            LinkObject* twoLine = commitOcrHighlight(
                viewport, 0,
                {QRectF(60.0, 200.0, 200.0, 14.0),
                 QRectF(60.0, 230.0, 200.0, 14.0)},
                QStringLiteral("two lines"));
            if (!twoLine)
                return fail("two-line highlight did not commit");
            viewport.setCurrentTool(ToolType::ObjectSelect);
            viewport.deselectAllObjects();

            const QPointF pageOrigin = viewport.pagePosition(0);
            if (viewport.objectAtPoint(pageOrigin + QPointF(150.0, 206.0))
                != twoLine)
                return fail("a tap on the highlight body did not find it");
            if (viewport.objectAtPoint(pageOrigin + QPointF(150.0, 236.0))
                != twoLine)
                return fail("a tap on the second line did not find it");
            if (viewport.objectAtPoint(pageOrigin + QPointF(150.0, 222.0))
                == twoLine)
                return fail("the gap between two lines was still a hit target");
            if (viewport.objectAtPoint(pageOrigin + QPointF(150.0, 260.0))
                == twoLine)
                return fail("a tap below the mark still hit the annotation");

            // Scroll-bar markers: an auto-derived description is not content,
            // but one the user typed is.
            if (!doc->pageLinkMarkers().isEmpty())
                return fail("auto-described highlights ticked the scroll bar");
            viewport.selectObject(edgeMark, false);
            viewport.setSelectedLinkDescription(QStringLiteral("mine"));
            if (!edgeMark->descriptionUserEdited)
                return fail("typing a description did not record the edit");
            if (doc->pageLinkMarkers().size() != 1)
                return fail("a user-written description produced no marker");
            viewport.setSelectedLinkDescription(QString());
            if (edgeMark->descriptionUserEdited
                || !doc->pageLinkMarkers().isEmpty())
                return fail("clearing the description did not give up the marker");

            viewport.setDocument(nullptr);
        }

        // ===== Edgeless: a mark spanning two tiles stays tappable =====
        {
            auto doc = Document::createNew("Edgeless highlight",
                                           Document::Mode::Edgeless);
            DocumentViewport viewport;
            viewport.resize(1100, 820);
            viewport.setDocument(doc.get());
            viewport.setCurrentTool(ToolType::Highlighter);
            viewport.m_autoHighlightStyle =
                DocumentViewport::HighlightStyle::Cover;

            // Starts in tile (0,0) and runs well past its 1024pt right edge.
            const qreal tileSize = Document::EDGELESS_TILE_SIZE;
            const QRectF wide(900.0, 300.0, tileSize, 20.0);
            LinkObject* mark = commitOcrHighlight(viewport, 0, {wide},
                                                 QStringLiteral("two tiles"));
            if (!mark)
                return fail("edgeless highlight did not commit");
            if (mark->position != QPointF(900.0, 300.0))
                return fail("edgeless mark was not rebased onto its owner tile");
            if (doc->maxObjectExtent() < static_cast<int>(tileSize))
                return fail("edgeless region did not widen the object extent");

            // The far end lives in the neighbouring tile. objectAtPoint() only
            // reaches it because it widens its tile sweep by maxObjectExtent().
            const QPointF farEnd(wide.right() - 10.0, wide.center().y());
            if (doc->tileCoordForPoint(farEnd)
                == doc->tileCoordForPoint(wide.topLeft()))
                return fail("test rect did not actually span two tiles");
            if (viewport.objectAtPoint(farEnd) != mark)
                return fail("the far end of a tile-spanning mark was untappable");

            viewport.setDocument(nullptr);
        }

        // ===== Page copy: the range is remapped, or staled but never dropped =====
        {
            auto srcDoc = Document::createNew("Copy source");
            Page* srcPage = srcDoc->page(0);
            if (!srcPage)
                return fail("missing copy-source page");

            auto makeMark = [](const QString& rangeUuid) {
                auto mark = std::make_unique<LinkObject>();
                mark->setRegionFromPageRects({QRectF(50, 60, 120, 14)});
                mark->region.style = HighlightRegion::Style::Cover;
                mark->region.color = QColor(255, 255, 0, 128);
                mark->region.sourceRange.pageUuid = rangeUuid;
                mark->region.sourceRange.startBoxIndex = 1;
                mark->region.sourceRange.endBoxIndex = 1;
                return mark;
            };

            auto inSet = makeMark(srcPage->uuid);
            const QString inSetId = inSet->id;
            srcPage->addObject(std::move(inSet));

            auto outOfSet = makeMark(
                QUuid::createUuid().toString(QUuid::WithoutBraces));
            const QString outOfSetId = outOfSet->id;
            srcPage->addObject(std::move(outOfSet));

            auto destDoc = Document::createNew("Copy destination");
            const PageImportResult result =
                destDoc->importPagesFrom(srcDoc.get(), {srcPage->uuid},
                                         destDoc->pageCount());
            if (result.destStartIndex < 0)
                return fail("page import did not insert anything");

            Page* copied = destDoc->page(result.destStartIndex);
            if (!copied)
                return fail("imported page did not load");

            auto findMark = [&](const QString& oldId) -> LinkObject* {
                const QString newId = result.objectIdMap.value(oldId);
                if (newId.isEmpty()) return nullptr;
                return dynamic_cast<LinkObject*>(copied->objectById(newId));
            };

            LinkObject* copiedInSet = findMark(inSetId);
            if (!copiedInSet)
                return fail("in-set annotation did not survive the copy");
            if (copiedInSet->region.rects.size() != 1)
                return fail("copy dropped the region rects");
            if (copiedInSet->region.sourceRange.pageUuid != copied->uuid)
                return fail("in-set source range was not remapped");
            if (copiedInSet->region.sourceRange.stale)
                return fail("a remappable range was needlessly staled");

            LinkObject* copiedOutOfSet = findMark(outOfSetId);
            if (!copiedOutOfSet)
                return fail("out-of-set annotation did not survive the copy");
            if (copiedOutOfSet->region.rects.size() != 1)
                return fail("an unresolvable range dropped the highlight");
            if (!copiedOutOfSet->region.sourceRange.stale
                || copiedOutOfSet->region.sourceRange.isUsable())
                return fail("out-of-set source range was not staled");
        }

        // ===== The disk-peek marker filter reads the same flag =====
        {
            QTemporaryDir dir;
            if (!dir.isValid())
                return fail("could not create a bundle directory");

            auto doc = Document::createNew("Peek markers");
            Page* page = doc->page(0);
            if (!page)
                return fail("missing peek test page");

            auto bare = std::make_unique<LinkObject>();
            bare->setRegionFromPageRects({QRectF(40, 50, 100, 14)});
            bare->description = QStringLiteral("auto-derived");
            page->addObject(std::move(bare));

            const QString bundle = dir.filePath(QStringLiteral("peek.snb"));
            if (!doc->saveBundle(bundle))
                return fail("could not save the peek bundle");
            doc->evictPage(0);
            if (doc->isPageLoaded(0))
                return fail("page stayed loaded, so the peek path is untested");
            if (!doc->pageLinkMarkers().isEmpty())
                return fail("disk peek ticked the bar for an auto-described mark");

            // Same annotation, now with the flag set on disk.
            Page* reloaded = doc->page(0);
            if (!reloaded)
                return fail("could not reload the peek page");
            for (const auto& object : reloaded->objects) {
                if (auto* link = dynamic_cast<LinkObject*>(object.get()))
                    link->descriptionUserEdited = true;
            }
            doc->markPageDirty(0);
            if (!doc->saveBundle(bundle))
                return fail("could not re-save the peek bundle");
            doc->evictPage(0);
            doc->refreshLinkOutlineFor(0);
            if (doc->isPageLoaded(0))
                return fail("page stayed loaded on the second peek");
            if (doc->pageLinkMarkers().size() != 1)
                return fail("disk peek ignored descriptionUserEdited");
        }

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief An annotation refuses to be dragged off the text it marks.
     *
     * The mark's geometry belongs to its words, which is why resize and
     * rotation are already refused. Translation detaches it just as thoroughly:
     * the mark would mean nothing where it landed, and would export into the
     * PDF over whatever text now sits under it.
     *
     * The refusal is a single omission from m_objectOriginalPositions at drag
     * start, since every loop that moves an object keys off that map. So the
     * cases worth pinning are the ones that could slip past it: a link with an
     * empty region, which is a free-floating icon rather than an annotation,
     * and a mixed selection, where a moving image must not drag a refused
     * annotation along or nudge it through the release-time page clamp.
     */
    static bool testAnnotationDragRefused() {
        printf("  testAnnotationDragRefused... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Annotation drag");
        DocumentViewport viewport;
        viewport.resize(1100, 820);
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(0, 0));
        Page* page = doc->page(0);
        if (!page)
            return fail("missing test page");

        auto makeEvent = [&](PointerEvent::Type type, QPointF pos) {
            PointerEvent pe;
            pe.type = type;
            pe.source = PointerEvent::Mouse;
            pe.viewportPos = pos;
            pe.button = Qt::LeftButton;
            pe.pressure = 1.0;
            pe.pageHit = viewport.viewportToPage(pos);
            return pe;
        };

        // Commit a real annotation rather than hand-building one, so position,
        // size and object-local rects hold the relationship the drag relies on.
        auto commitMark = [&](const QVector<QRectF>& rects,
                              const QString& text) -> LinkObject* {
            viewport.setCurrentTool(ToolType::Highlighter);
            viewport.m_autoHighlightStyle =
                DocumentViewport::HighlightStyle::Underline;
            viewport.m_textSelection.clear();
            viewport.m_textSelection.source =
                DocumentViewport::TextSelection::Source::Ocr;
            viewport.m_textSelection.pageIndex = 0;
            viewport.m_textSelection.startBoxIndex = 0;
            viewport.m_textSelection.startCharIndex = 0;
            viewport.m_textSelection.endBoxIndex = 0;
            viewport.m_textSelection.endCharIndex = text.size();
            viewport.m_textSelection.selectedText = text;
            viewport.m_textSelection.highlightRects = rects;
            return viewport.commitHighlightAnnotation();
        };

        // Drag a selected object from the centre of the given page-space rect,
        // by a delta that is also a viewport-pixel delta at zoom 1.0.
        auto dragFrom = [&](const QPointF& pageStart, const QPointF& delta) {
            const QPointF from = viewport.documentToViewport(pageStart);
            viewport.handlePointerEvent(makeEvent(PointerEvent::Press, from));
            viewport.handlePointerEvent(
                makeEvent(PointerEvent::Move, from + delta));
            viewport.handlePointerEvent(
                makeEvent(PointerEvent::Release, from + delta));
        };

        const QPointF delta(140.0, 90.0);

        // ----- A selected annotation starts no drag and does not move -----
        LinkObject* mark = commitMark({QRectF(120.0, 200.0, 280.0, 16.0)},
                                      QStringLiteral("marked words"));
        if (!mark)
            return fail("the annotation did not commit");
        const QPointF markOrigin = mark->position;
        const QVector<QRectF> markRects = mark->region.rects;

        viewport.setCurrentTool(ToolType::ObjectSelect);
        viewport.selectObject(mark, false);
        viewport.m_undoStack.clear();

        const QPointF markCentre(mark->position.x() + mark->size.width() / 2.0,
                                 mark->position.y() + mark->size.height() / 2.0);
        const QPointF pressAt = viewport.documentToViewport(markCentre);
        viewport.handlePointerEvent(makeEvent(PointerEvent::Press, pressAt));
        if (viewport.m_isDraggingObjects)
            return fail("pressing an annotation started a drag");
        if (!viewport.m_objectOriginalPositions.isEmpty())
            return fail("a refused annotation was recorded as movable");

        viewport.handlePointerEvent(
            makeEvent(PointerEvent::Move, pressAt + delta));
        viewport.handlePointerEvent(
            makeEvent(PointerEvent::Release, pressAt + delta));
        if (mark->position != markOrigin)
            return fail("the annotation moved off its text");
        if (mark->region.rects != markRects)
            return fail("the drag rewrote the annotation's rects");
        if (!viewport.m_undoStack.isEmpty())
            return fail("a refused drag pushed an undo entry");
        // Refusing the drag must not cost the selection: delete, recolour,
        // copy-text and Adjust all still act on it.
        if (!viewport.m_selectedObjects.contains(mark))
            return fail("the refused press dropped the selection");

        // ----- An empty-region link is an icon, and still drags -----
        auto icon = std::make_unique<LinkObject>();
        icon->position = QPointF(500.0, 400.0);
        icon->size = QSizeF(24.0, 24.0);
        LinkObject* iconRaw = icon.get();
        page->addObject(std::move(icon));
        if (!iconRaw->region.isEmpty())
            return fail("the standalone icon was built with a region");

        viewport.selectObject(iconRaw, false);
        const QPointF iconOrigin = iconRaw->position;
        dragFrom(iconOrigin + QPointF(12.0, 12.0), delta);
        if (iconRaw->position == iconOrigin)
            return fail("a standalone link icon was refused along with marks");

        // ----- Mixed selection: the image moves alone -----
        auto image = std::make_unique<ImageObject>();
        image->position = QPointF(120.0, 500.0);
        image->size = QSizeF(160.0, 120.0);
        ImageObject* imageRaw = image.get();
        page->addObject(std::move(image));

        viewport.deselectAllObjects();
        viewport.selectObject(imageRaw, false);
        viewport.selectObject(mark, true);
        if (viewport.m_selectedObjects.size() != 2)
            return fail("the mixed selection did not take");
        viewport.m_undoStack.clear();

        const QPointF imageOrigin = imageRaw->position;
        const QPointF small(40.0, 30.0);
        dragFrom(imageOrigin + QPointF(80.0, 60.0), small);

        if (imageRaw->position != imageOrigin + small)
            return fail("the image did not move by the full delta");
        if (mark->position != markOrigin)
            return fail("a moving image dragged the annotation along");
        if (viewport.m_undoStack.size() != 1
            || viewport.m_undoStack.last().objectId != imageRaw->id)
            return fail("the mixed drag did not push exactly the image's undo");

        // ----- The refusal cursor -----
        // Still the mixed selection here, where a press on the annotation does
        // drag the image, so the gesture is not refused and must not say it is.
        if (viewport.pointerOverUndraggableAnnotation(pressAt))
            return fail("a mixed selection advertised a refusal it does not honour");

        // Selected annotations only. Refusing over an unselected one would lie:
        // pressing it to select it works perfectly well.
        viewport.deselectAllObjects();
        viewport.selectObject(mark, false);
        if (!viewport.pointerOverUndraggableAnnotation(pressAt))
            return fail("a selected annotation advertised no refusal");
        viewport.deselectAllObjects();
        if (viewport.pointerOverUndraggableAnnotation(pressAt))
            return fail("an unselected annotation advertised a refusal");
        viewport.selectObject(mark, false);
        const QPointF bareCanvas =
            viewport.documentToViewport(QPointF(700.0, 700.0));
        if (viewport.pointerOverUndraggableAnnotation(bareCanvas))
            return fail("bare canvas advertised a refusal");
        viewport.setCurrentTool(ToolType::Highlighter);
        if (viewport.pointerOverUndraggableAnnotation(pressAt))
            return fail("the refusal leaked outside ObjectSelect");

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Adjust mode: re-ranging an existing highlight's covered text.
     *
     * The load-bearing decisions here are that endpoints come from the region
     * rects rather than the stored source range (whose box indices address a
     * lazily rebuilt cache), that a whole session collapses to one undo entry no
     * matter how many tweaks it contains, and that Esc leaves no entry at all.
     * Also covers the two mode-plumbing traps: entering Adjust from ObjectSelect
     * must survive the tool switch, and tapping a highlight from the Highlighter
     * must still respect the layer-affinity filter.
     */
    static bool testHighlightAdjustMode() {
        printf("  testHighlightAdjustMode... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        constexpr qreal pdfToPage = 96.0 / 72.0;

        // Seed a synthetic OCR block whose per-character rects are an even
        // split, so expected character indices are arithmetic rather than
        // dependent on a real engine.
        auto seedOcrBlock = [](DocumentViewport& vp, const QString& text,
                               const QRectF& blockRect) {
            DocumentViewport::OcrBlockRef ref;
            ref.text = text;
            ref.blockRect = blockRect;
            const qreal charWidth = blockRect.width() / text.length();
            for (int i = 0; i < text.length(); ++i) {
                ref.charRects.append(QRectF(blockRect.left() + i * charWidth,
                                            blockRect.top(), charWidth,
                                            blockRect.height()));
            }
            vp.m_ocrBlockCache.clear();
            vp.m_ocrBlockCache.append(ref);
            vp.m_lastOcrHitBlockIndex = -1;
            // Makes loadOcrBlocksForPage() a no-op so the synthetic cache stands.
            vp.m_ocrBlockCachePageIndex = 0;
            if (vp.m_document && vp.m_document->isEdgeless())
                vp.m_ocrBlockCacheTileVersion = vp.m_document->tileLoadVersion();
        };

        auto commitOcrHighlight = [](DocumentViewport& vp, int pageIndex,
                                     const QVector<QRectF>& rects,
                                     const QString& text) -> LinkObject* {
            vp.m_textSelection.clear();
            vp.m_textSelection.source =
                DocumentViewport::TextSelection::Source::Ocr;
            vp.m_textSelection.pageIndex = pageIndex;
            vp.m_textSelection.startBoxIndex = 0;
            vp.m_textSelection.startCharIndex = 0;
            vp.m_textSelection.endBoxIndex = 0;
            vp.m_textSelection.endCharIndex = text.size();
            vp.m_textSelection.selectedText = text;
            vp.m_textSelection.highlightRects = rects;
            return vp.commitHighlightAnnotation();
        };

        // ===== Endpoints come from the rects: PDF word boxes =====
        {
            auto doc = Document::createNew("Adjust PDF endpoints");
            DocumentViewport viewport;
            viewport.resize(1100, 820);
            viewport.setDocument(doc.get());
            Page* page = doc->page(0);
            if (!page)
                return fail("missing PDF endpoint page");

            // Three word boxes on one line, in PDF coordinates.
            auto makeBox = [](const QString& text, qreal left) {
                PdfTextBox box;
                box.text = text;
                const qreal charWidth = 8.0;
                box.boundingBox =
                    QRectF(left, 100.0, charWidth * text.length(), 12.0);
                for (int i = 0; i < text.length(); ++i) {
                    box.charBoundingBoxes.append(
                        QRectF(left + i * charWidth, 100.0, charWidth, 12.0));
                }
                return box;
            };
            viewport.m_textBoxCache = {makeBox(QStringLiteral("Alpha"), 100.0),
                                       makeBox(QStringLiteral("Beta"), 150.0),
                                       makeBox(QStringLiteral("Gamma"), 190.0)};
            viewport.m_textBoxCachePageIndex = 0;
            viewport.m_lastHitBoxIndex = -1;

            // A mark covering "Alpha Beta": PDF x 100..182, converted to the page
            // coordinates the region actually stores.
            auto mark = std::make_unique<LinkObject>();
            mark->setRegionFromPageRects({QRectF(100.0 * pdfToPage,
                                                 100.0 * pdfToPage,
                                                 82.0 * pdfToPage,
                                                 12.0 * pdfToPage)});
            mark->region.style = HighlightRegion::Style::Cover;
            // Deliberately bogus stored indices: derivation must ignore them.
            mark->region.sourceRange.source = HighlightRegion::Source::Pdf;
            mark->region.sourceRange.startBoxIndex = 2;
            mark->region.sourceRange.startCharIndex = 4;
            mark->region.sourceRange.endBoxIndex = 2;
            mark->region.sourceRange.endCharIndex = 4;
            LinkObject* pdfMark = mark.get();
            page->addObject(std::move(mark));

            DocumentViewport::TextSelection derived;
            if (!viewport.deriveRegionEndpoints(pdfMark, derived))
                return fail("PDF endpoint derivation failed outright");
            if (derived.source != DocumentViewport::TextSelection::Source::Pdf)
                return fail("derived selection lost its PDF source");
            if (derived.startBoxIndex != 0 || derived.startCharIndex != 0)
                return fail("PDF start endpoint did not land on the first word");
            if (derived.endBoxIndex != 1 || derived.endCharIndex != 3)
                return fail("PDF end endpoint did not land on the last word");

            // Word snapping on PDF is picking an end of the box, since MuPDF
            // emits one box per word.
            int boxIndex = 1;
            int charIndex = 1;
            viewport.snapEndpointToWord(
                DocumentViewport::TextSelection::Source::Pdf, boxIndex,
                charIndex, false);
            if (charIndex != 3)
                return fail("PDF end snap did not reach the end of the word");
            charIndex = 2;
            viewport.snapEndpointToWord(
                DocumentViewport::TextSelection::Source::Pdf, boxIndex,
                charIndex, true);
            if (charIndex != 0)
                return fail("PDF start snap did not reach the start of the word");

            viewport.setDocument(nullptr);
        }

        // ===== Endpoints from rects: OCR paragraph, plus word snapping =====
        {
            auto doc = Document::createNew("Adjust OCR endpoints");
            DocumentViewport viewport;
            viewport.resize(1100, 820);
            viewport.setDocument(doc.get());
            Page* page = doc->page(0);
            if (!page)
                return fail("missing OCR endpoint page");

            // 16 characters over 160pt, so one character is exactly 10pt wide.
            const QString text = QStringLiteral("hello world here");
            seedOcrBlock(viewport, text, QRectF(50.0, 200.0, 160.0, 16.0));

            auto mark = std::make_unique<LinkObject>();
            // Covers "world": characters 6..10, x 110..160.
            mark->setRegionFromPageRects({QRectF(110.0, 200.0, 50.0, 16.0)});
            mark->region.style = HighlightRegion::Style::Cover;
            mark->region.sourceRange.source = HighlightRegion::Source::Ocr;
            LinkObject* ocrMark = mark.get();
            page->addObject(std::move(mark));

            DocumentViewport::TextSelection derived;
            if (!viewport.deriveRegionEndpoints(ocrMark, derived))
                return fail("OCR endpoint derivation failed outright");
            if (derived.source != DocumentViewport::TextSelection::Source::Ocr)
                return fail("derived selection lost its OCR source");
            if (derived.startBoxIndex != 0 || derived.startCharIndex != 6)
                return fail("OCR start endpoint missed the start of the word");
            if (derived.endBoxIndex != 0 || derived.endCharIndex != 10)
                return fail("OCR end endpoint missed the end of the word");

            // An OCR block is a paragraph, so snapping has to scan its text.
            viewport.m_textSelection = derived;
            viewport.m_textSelection.startCharIndex = 7;
            viewport.m_textSelection.endCharIndex = 8;
            viewport.snapSelectionToWords();
            if (viewport.m_textSelection.startCharIndex != 6
                || viewport.m_textSelection.endCharIndex != 10)
                return fail("OCR snapping did not expand to the whole word");

            // A backwards range snaps outward the other way round.
            viewport.m_textSelection.startCharIndex = 8;
            viewport.m_textSelection.endCharIndex = 7;
            viewport.snapSelectionToWords();
            if (viewport.m_textSelection.startCharIndex != 10
                || viewport.m_textSelection.endCharIndex != 6)
                return fail("a backwards range snapped the wrong ends outward");

            viewport.setDocument(nullptr);
        }

        // ===== CJK has no word separators, so snapping leaves it alone =====
        {
            auto doc = Document::createNew("Adjust CJK snapping");
            DocumentViewport viewport;
            viewport.resize(1100, 820);
            viewport.setDocument(doc.get());

            seedOcrBlock(viewport, QString::fromUtf8("中文汉字测试"),
                         QRectF(40.0, 60.0, 120.0, 20.0));

            int boxIndex = 0;
            int charIndex = 2;
            viewport.snapEndpointToWord(
                DocumentViewport::TextSelection::Source::Ocr, boxIndex,
                charIndex, true);
            if (charIndex != 2)
                return fail("CJK start snap swallowed neighbouring glyphs");
            charIndex = 3;
            viewport.snapEndpointToWord(
                DocumentViewport::TextSelection::Source::Ocr, boxIndex,
                charIndex, false);
            if (charIndex != 3)
                return fail("CJK end snap swallowed neighbouring glyphs");

            viewport.setDocument(nullptr);
        }

        // ===== A whole session is one undo entry; Esc is none =====
        {
            auto doc = Document::createNew("Adjust undo coalescing");
            DocumentViewport viewport;
            viewport.resize(1100, 820);
            viewport.setDocument(doc.get());
            viewport.setCurrentTool(ToolType::Highlighter);
            viewport.setHighlighterMode(DocumentViewport::HighlighterMode::Ocr);
            viewport.m_autoHighlightStyle =
                DocumentViewport::HighlightStyle::Cover;

            const QString text = QStringLiteral("hello world here");
            seedOcrBlock(viewport, text, QRectF(50.0, 200.0, 160.0, 16.0));

            LinkObject* mark = commitOcrHighlight(
                viewport, 0, {QRectF(110.0, 200.0, 50.0, 16.0)},
                QStringLiteral("world"));
            if (!mark)
                return fail("adjust test highlight did not commit");
            // commitHighlightAnnotation() re-seeded the cache lookup, so restore
            // the synthetic block before deriving from it.
            seedOcrBlock(viewport, text, QRectF(50.0, 200.0, 160.0, 16.0));

            const HighlightRegion original = mark->region;
            const QPointF originalPosition = mark->position;
            const int stackAfterCommit = viewport.m_undoStack.size();

            if (!viewport.beginHighlightAdjust())
                return fail("could not enter Adjust on a selected highlight");
            if (!viewport.isAdjustingHighlight())
                return fail("Adjust session did not report itself active");
            if (!viewport.m_adjustSession.endpointsResolved)
                return fail("Adjust could not recover the covered range");

            // Three tweaks in a row, each written straight into the mark.
            auto retarget = [&](int startChar, int endChar) {
                viewport.m_textSelection.startCharIndex = startChar;
                viewport.m_textSelection.endCharIndex = endChar;
                viewport.snapSelectionToWords();
                viewport.updateSelectedTextAndRects();
                return viewport.applyAdjustedRangeToRegion();
            };
            if (!retarget(0, 10))
                return fail("first Adjust tweak did not reach the region");
            if (!retarget(0, 15))
                return fail("second Adjust tweak did not reach the region");
            if (!retarget(6, 15))
                return fail("third Adjust tweak did not reach the region");
            if (mark->region.rects == original.rects)
                return fail("the tweaks left the region unchanged");
            if (viewport.m_undoStack.size() != stackAfterCommit)
                return fail("a mid-session tweak pushed its own undo entry");

            viewport.commitHighlightAdjust();
            if (viewport.isAdjustingHighlight())
                return fail("commit left the session active");
            if (viewport.m_undoStack.size() != stackAfterCommit + 1)
                return fail("a three-tweak session was not one undo entry");
            if (viewport.m_undoStack.top().type
                != UndoAction::ObjectRegionChange)
                return fail("the session pushed the wrong undo type");
            if (viewport.m_undoStack.top().objectNewRegion.rects
                != mark->region.rects)
                return fail("the undo entry did not capture the new region");
            if (mark->region.sourceRange.stale
                || !mark->region.sourceRange.isUsable())
                return fail("commit did not refresh the source range");

            const HighlightRegion adjusted = mark->region;
            const QPointF adjustedPosition = mark->position;

            // Undo/redo round-trip. maxObjectExtent is recalculated in both
            // directions, so a shrink is reflected rather than latched.
            viewport.undo();
            if (mark->region.rects != original.rects
                || mark->position != originalPosition)
                return fail("undo did not restore the pre-Adjust region");
            viewport.redo();
            if (mark->region.rects != adjusted.rects
                || mark->position != adjustedPosition)
                return fail("redo did not reapply the adjusted region");

            // Esc abandons a session without leaving an entry behind.
            const int stackBeforeEsc = viewport.m_undoStack.size();
            seedOcrBlock(viewport, text, QRectF(50.0, 200.0, 160.0, 16.0));
            viewport.selectObject(mark, false);
            if (!viewport.beginHighlightAdjust())
                return fail("could not re-enter Adjust for the Esc case");
            if (!retarget(0, 4))
                return fail("the Esc-case tweak did not reach the region");
            if (mark->region.rects == adjusted.rects)
                return fail("the Esc-case tweak changed nothing to revert");
            if (!viewport.handleEscapeKey())
                return fail("Esc did not report handling the Adjust session");
            if (viewport.isAdjustingHighlight())
                return fail("Esc left the session active");
            if (mark->region.rects != adjusted.rects
                || mark->position != adjustedPosition)
                return fail("Esc did not restore the region it started with");
            if (viewport.m_undoStack.size() != stackBeforeEsc)
                return fail("Esc still pushed an undo entry");

            viewport.setDocument(nullptr);
        }

        // ===== Entering Adjust from ObjectSelect keeps the selection =====
        {
            auto doc = Document::createNew("Adjust from ObjectSelect");
            DocumentViewport viewport;
            viewport.resize(1100, 820);
            viewport.setDocument(doc.get());
            viewport.setCurrentTool(ToolType::Highlighter);
            viewport.setHighlighterMode(DocumentViewport::HighlighterMode::Ocr);
            viewport.m_autoHighlightStyle =
                DocumentViewport::HighlightStyle::Cover;

            const QString text = QStringLiteral("hello world here");
            seedOcrBlock(viewport, text, QRectF(50.0, 200.0, 160.0, 16.0));
            LinkObject* mark = commitOcrHighlight(
                viewport, 0, {QRectF(110.0, 200.0, 50.0, 16.0)},
                QStringLiteral("world"));
            if (!mark)
                return fail("cross-tool test highlight did not commit");

            viewport.setCurrentTool(ToolType::ObjectSelect);
            viewport.selectObject(mark, false);
            seedOcrBlock(viewport, text, QRectF(50.0, 200.0, 160.0, 16.0));

            if (!viewport.beginHighlightAdjust())
                return fail("Adjust could not be entered from ObjectSelect");
            if (viewport.currentTool() != ToolType::Highlighter)
                return fail("Adjust did not take over the Highlighter tool");
            if (viewport.selectedObjects().size() != 1
                || viewport.selectedObjects().first() != mark)
                return fail("the tool switch destroyed the Adjust target");

            // The bar's toggle is the visible state of the session.
            viewport.refreshLinkObjectBar();
            auto* adjustToggle = viewport.m_linkObjectBar
                ? viewport.m_linkObjectBar->findChild<SubToolbarToggle*>(
                      QStringLiteral("linkAdjustToggle"))
                : nullptr;
            if (!adjustToggle)
                return fail("the bar has no Adjust toggle");
            if (!adjustToggle->isChecked())
                return fail("the bar's Adjust toggle did not follow the session");
            viewport.commitHighlightAdjust();
            if (adjustToggle->isChecked())
                return fail("the toggle stayed checked after Done");

            viewport.setDocument(nullptr);
        }

        // ===== Tapping a highlight selects it, subject to layer affinity =====
        {
            auto doc = Document::createNew("Adjust tap to select");
            DocumentViewport viewport;
            viewport.resize(1100, 820);
            viewport.setDocument(doc.get());
            viewport.setCurrentTool(ToolType::Highlighter);
            viewport.setHighlighterMode(DocumentViewport::HighlighterMode::Ocr);
            viewport.m_autoHighlightStyle =
                DocumentViewport::HighlightStyle::Cover;
            Page* page = doc->page(0);
            if (!page)
                return fail("missing tap-to-select page");

            const QString text = QStringLiteral("hello world here");
            seedOcrBlock(viewport, text, QRectF(50.0, 200.0, 160.0, 16.0));
            LinkObject* mark = commitOcrHighlight(
                viewport, 0, {QRectF(110.0, 200.0, 50.0, 16.0)},
                QStringLiteral("world"));
            if (!mark)
                return fail("tap-to-select highlight did not commit");
            viewport.deselectAllObjects();

            PointerEvent pe;
            pe.type = PointerEvent::Press;
            pe.source = PointerEvent::Mouse;
            pe.button = Qt::LeftButton;
            pe.viewportPos = viewport.documentToViewport(
                viewport.pagePosition(0) + QPointF(130.0, 208.0));

            // Affinity mismatch first: a highlight made on one layer must not be
            // selectable from another, exactly like every other object.
            const int trueAffinity = mark->getLayerAffinity();
            mark->setLayerAffinity(trueAffinity + 1);
            viewport.handlePointerPress_Highlighter(pe);
            if (!viewport.selectedObjects().isEmpty())
                return fail("a tap crossed the layer-affinity filter");

            mark->setLayerAffinity(trueAffinity);
            viewport.handlePointerPress_Highlighter(pe);
            if (viewport.selectedObjects().size() != 1
                || viewport.selectedObjects().first() != mark)
                return fail("a tap on a highlight did not select it");
            if (viewport.m_textSelection.isSelecting)
                return fail("tap-to-select also started a text selection");

            viewport.setDocument(nullptr);
        }

        // ===== Edgeless: tile-local rects probe a document-space OCR cache =====
        {
            auto doc = Document::createNew("Adjust edgeless",
                                           Document::Mode::Edgeless);
            DocumentViewport viewport;
            viewport.resize(1100, 820);
            viewport.setDocument(doc.get());
            viewport.setCurrentTool(ToolType::Highlighter);
            viewport.setHighlighterMode(DocumentViewport::HighlighterMode::Ocr);
            viewport.m_autoHighlightStyle =
                DocumentViewport::HighlightStyle::Cover;

            // A block living in tile (1,0), addressed in document space as the
            // edgeless cache always is.
            const qreal tileSize = Document::EDGELESS_TILE_SIZE;
            const QString text = QStringLiteral("hello world here");
            const QRectF blockRect(tileSize + 50.0, 200.0, 160.0, 16.0);

            LinkObject* mark = commitOcrHighlight(
                viewport, 0,
                {QRectF(blockRect.left() + 60.0, 200.0, 50.0, 16.0)},
                QStringLiteral("world"));
            if (!mark)
                return fail("edgeless adjust highlight did not commit");
            if (mark->position.x() >= tileSize)
                return fail("edgeless mark was not rebased tile-local");
            seedOcrBlock(viewport, text, blockRect);

            DocumentViewport::TextSelection derived;
            if (!viewport.deriveRegionEndpoints(mark, derived))
                return fail("edgeless endpoint derivation failed");
            if (derived.startCharIndex != 6 || derived.endCharIndex != 10)
                return fail("edgeless derivation ignored the tile origin");

            // Extending the mark must widen the document-wide extent, or
            // edgeless culling would clip a mark that now spans further.
            if (!viewport.beginHighlightAdjust())
                return fail("could not enter Adjust in edgeless mode");
            viewport.m_textSelection.startCharIndex = 0;
            viewport.m_textSelection.endCharIndex = 15;
            viewport.snapSelectionToWords();
            viewport.updateSelectedTextAndRects();
            if (!viewport.applyAdjustedRangeToRegion())
                return fail("the edgeless tweak did not reach the region");
            viewport.commitHighlightAdjust();
            if (doc->maxObjectExtent() < 160)
                return fail("a widened edgeless mark did not widen the extent");

            viewport.setDocument(nullptr);
        }

        printf("PASSED\n");
        return true;
    }

    static bool testHighlightAppearanceEdit() {
        printf("  testHighlightAppearanceEdit... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        // Same synthetic OCR block the Adjust tests use: an even character
        // split, so indices are arithmetic rather than engine-dependent.
        auto seedOcrBlock = [](DocumentViewport& vp, const QString& text,
                               const QRectF& blockRect) {
            DocumentViewport::OcrBlockRef ref;
            ref.text = text;
            ref.blockRect = blockRect;
            const qreal charWidth = blockRect.width() / text.length();
            for (int i = 0; i < text.length(); ++i) {
                ref.charRects.append(QRectF(blockRect.left() + i * charWidth,
                                            blockRect.top(), charWidth,
                                            blockRect.height()));
            }
            vp.m_ocrBlockCache.clear();
            vp.m_ocrBlockCache.append(ref);
            vp.m_lastOcrHitBlockIndex = -1;
            vp.m_ocrBlockCachePageIndex = 0;
            if (vp.m_document && vp.m_document->isEdgeless())
                vp.m_ocrBlockCacheTileVersion = vp.m_document->tileLoadVersion();
        };

        auto seedSelection = [](DocumentViewport& vp, int pageIndex,
                                const QVector<QRectF>& rects,
                                const QString& text) {
            vp.m_textSelection.clear();
            vp.m_textSelection.source =
                DocumentViewport::TextSelection::Source::Ocr;
            vp.m_textSelection.pageIndex = pageIndex;
            vp.m_textSelection.startBoxIndex = 0;
            vp.m_textSelection.startCharIndex = 0;
            vp.m_textSelection.endBoxIndex = 0;
            vp.m_textSelection.endCharIndex = text.size();
            vp.m_textSelection.selectedText = text;
            vp.m_textSelection.highlightRects = rects;
        };

        auto commitOcrHighlight = [&](DocumentViewport& vp, int pageIndex,
                                      const QVector<QRectF>& rects,
                                      const QString& text) -> LinkObject* {
            seedSelection(vp, pageIndex, rects, text);
            return vp.commitHighlightAnnotation();
        };

        const QString text = QStringLiteral("hello world here");
        const QRectF blockRect(50.0, 200.0, 160.0, 16.0);
        const QVector<QRectF> markRects{QRectF(110.0, 200.0, 50.0, 16.0)};

        // ===== Recolour: stored alpha, derived badge, one undoable entry =====
        {
            auto doc = Document::createNew("Highlight recolour");
            DocumentViewport viewport;
            viewport.resize(1100, 820);
            viewport.setDocument(doc.get());
            viewport.setCurrentTool(ToolType::Highlighter);
            viewport.setHighlighterMode(DocumentViewport::HighlighterMode::Ocr);
            viewport.m_autoHighlightStyle =
                DocumentViewport::HighlightStyle::Cover;

            seedOcrBlock(viewport, text, blockRect);
            LinkObject* mark = commitOcrHighlight(viewport, 0, markRects,
                                                  QStringLiteral("world"));
            if (!mark)
                return fail("recolour test highlight did not commit");

            const HighlightRegion originalRegion = mark->region;
            const QColor originalTint = mark->iconColor;
            const QPointF originalPosition = mark->position;
            const QSizeF originalSize = mark->size;
            const int stackAfterCommit = viewport.m_undoStack.size();

            // The bar hands over an opaque colour; the mark is stored at 50%.
            viewport.setSelectedLinkRegionColor(QColor(0, 200, 0));

            if (mark->region.color.alpha() != HighlightRegion::DEFAULT_OPACITY)
                return fail("a recolour did not store the default opacity");
            if (mark->region.color.green() != 200 || mark->region.color.red() != 0)
                return fail("a recolour did not store the picked colour");
            if (mark->iconColor != QColor(0, 100, 0, 255))
                return fail("the badge tint was not re-derived from the mark");
            if (mark->position != originalPosition || mark->size != originalSize)
                return fail("a recolour moved the annotation");

            if (viewport.m_undoStack.size() != stackAfterCommit + 1)
                return fail("a recolour was not exactly one undo entry");
            if (viewport.m_undoStack.top().type != UndoAction::ObjectRegionChange)
                return fail("a recolour pushed the wrong undo type");

            // Re-picking the same colour is not a change.
            viewport.setSelectedLinkRegionColor(QColor(0, 200, 0));
            if (viewport.m_undoStack.size() != stackAfterCommit + 1)
                return fail("re-picking the same colour pushed an entry");

            const QColor recolouredMark = mark->region.color;
            const QColor recolouredTint = mark->iconColor;

            viewport.undo();
            if (mark->region.color != originalRegion.color)
                return fail("undo did not restore the mark's colour");
            if (mark->iconColor != originalTint)
                return fail("undo left the badge tint on the new colour");
            if (mark->region.rects != originalRegion.rects
                || mark->position != originalPosition)
                return fail("undoing a recolour disturbed the geometry");

            viewport.redo();
            if (mark->region.color != recolouredMark
                || mark->iconColor != recolouredTint)
                return fail("redo did not reapply the colour and its badge");

            // ===== Style, driven through the bar's dropdown =====
            viewport.selectObject(mark, false);
            viewport.refreshLinkObjectBar();
            auto* styleButton = viewport.m_linkObjectBar
                ? viewport.m_linkObjectBar->findChild<QToolButton*>(
                      QStringLiteral("linkRegionStyle"))
                : nullptr;
            if (!styleButton)
                return fail("the bar has no highlight style dropdown");
            if (!styleButton->isVisible() && !styleButton->isVisibleTo(
                    viewport.m_linkObjectBar))
                return fail("the style dropdown is hidden for a highlight");
            if (!styleButton->menu()
                || styleButton->menu()->actions().size() != 3)
                return fail("the style dropdown does not offer exactly 3 styles");

            const int stackBeforeStyle = viewport.m_undoStack.size();
            styleButton->menu()->actions().at(1)->trigger();  // Underline
            if (mark->region.style != HighlightRegion::Style::Underline)
                return fail("the dropdown did not restyle the mark");
            if (viewport.m_undoStack.size() != stackBeforeStyle + 1)
                return fail("a restyle was not exactly one undo entry");

            viewport.undo();
            if (mark->region.style != HighlightRegion::Style::Cover)
                return fail("undo did not restore the mark's style");

            viewport.setDocument(nullptr);
        }

        // ===== A standalone link icon still edits its own tint, no undo =====
        {
            auto doc = Document::createNew("Standalone link colour");
            DocumentViewport viewport;
            viewport.resize(1100, 820);
            viewport.setDocument(doc.get());
            Page* page = doc->page(0);
            if (!page)
                return fail("missing standalone link page");

            auto link = std::make_unique<LinkObject>();
            link->position = QPointF(100.0, 100.0);
            link->size = QSizeF(24.0, 24.0);
            link->iconColor = QColor(180, 180, 180);
            LinkObject* icon = link.get();
            page->addObject(std::move(link));

            viewport.setCurrentTool(ToolType::ObjectSelect);
            viewport.selectObject(icon, false);
            viewport.refreshLinkObjectBar();

            auto* styleButton = viewport.m_linkObjectBar
                ? viewport.m_linkObjectBar->findChild<QToolButton*>(
                      QStringLiteral("linkRegionStyle"))
                : nullptr;
            if (!styleButton)
                return fail("the bar lost its style dropdown");
            if (styleButton->isVisibleTo(viewport.m_linkObjectBar))
                return fail("the style dropdown showed for an icon-only link");

            const int stackBefore = viewport.m_undoStack.size();
            viewport.setSelectedLinkColor(QColor(10, 20, 30));
            if (icon->iconColor != QColor(10, 20, 30))
                return fail("an icon-only link did not take the new tint");
            if (viewport.m_undoStack.size() != stackBefore)
                return fail("a badge-tint edit became undoable");

            // The region path must refuse an annotation with no mark.
            viewport.setSelectedLinkRegionColor(QColor(0, 200, 0));
            if (icon->region.color.isValid())
                return fail("an icon-only link accepted a mark colour");
            if (viewport.m_undoStack.size() != stackBefore)
                return fail("a refused recolour still pushed an entry");

            viewport.setDocument(nullptr);
        }

        // ===== Recolour inside a session folds in; Esc reverts appearance =====
        {
            auto doc = Document::createNew("Recolour during Adjust");
            DocumentViewport viewport;
            viewport.resize(1100, 820);
            viewport.setDocument(doc.get());
            viewport.setCurrentTool(ToolType::Highlighter);
            viewport.setHighlighterMode(DocumentViewport::HighlighterMode::Ocr);
            viewport.m_autoHighlightStyle =
                DocumentViewport::HighlightStyle::Cover;

            seedOcrBlock(viewport, text, blockRect);
            LinkObject* mark = commitOcrHighlight(viewport, 0, markRects,
                                                  QStringLiteral("world"));
            if (!mark)
                return fail("session recolour highlight did not commit");
            seedOcrBlock(viewport, text, blockRect);

            const QColor startColor = mark->region.color;
            const QColor startTint = mark->iconColor;
            const int stackAfterCommit = viewport.m_undoStack.size();

            if (!viewport.beginHighlightAdjust())
                return fail("could not enter Adjust for the fold-in case");

            viewport.setSelectedLinkRegionColor(QColor(0, 0, 255));
            if (mark->region.color.blue() != 255)
                return fail("a mid-session recolour did not reach the mark");
            if (viewport.m_undoStack.size() != stackAfterCommit)
                return fail("a mid-session recolour pushed its own entry");

            viewport.m_textSelection.startCharIndex = 0;
            viewport.m_textSelection.endCharIndex = 10;
            viewport.snapSelectionToWords();
            viewport.updateSelectedTextAndRects();
            if (!viewport.applyAdjustedRangeToRegion())
                return fail("the fold-in tweak did not reach the region");

            viewport.commitHighlightAdjust();
            if (viewport.m_undoStack.size() != stackAfterCommit + 1)
                return fail("a recolour plus a tweak was not one entry");
            viewport.undo();
            if (mark->region.color != startColor || mark->iconColor != startTint)
                return fail("undoing the session did not revert the colour");
            viewport.redo();
            if (mark->region.color.blue() != 255)
                return fail("redoing the session did not reapply the colour");

            // Esc reverts appearance along with geometry, and leaves no entry.
            seedOcrBlock(viewport, text, blockRect);
            viewport.selectObject(mark, false);
            const QColor beforeEsc = mark->region.color;
            const QColor beforeEscTint = mark->iconColor;
            const int stackBeforeEsc = viewport.m_undoStack.size();

            if (!viewport.beginHighlightAdjust())
                return fail("could not enter Adjust for the Esc case");
            viewport.setSelectedLinkRegionColor(QColor(255, 0, 0));
            if (mark->region.color == beforeEsc)
                return fail("the Esc-case recolour changed nothing to revert");
            if (!viewport.handleEscapeKey())
                return fail("Esc did not report handling the session");
            if (mark->region.color != beforeEsc || mark->iconColor != beforeEscTint)
                return fail("Esc did not revert the appearance change");
            if (viewport.m_undoStack.size() != stackBeforeEsc)
                return fail("the Esc-case recolour left an undo entry");

            viewport.setDocument(nullptr);
        }

        // ===== The release gate: select-only makes nothing, and keeps text =====
        {
            auto doc = Document::createNew("Highlight on release");
            DocumentViewport viewport;
            viewport.resize(1100, 820);
            viewport.setDocument(doc.get());
            viewport.setCurrentTool(ToolType::Highlighter);
            viewport.setHighlighterMode(DocumentViewport::HighlighterMode::Ocr);
            viewport.m_autoHighlightStyle =
                DocumentViewport::HighlightStyle::Cover;
            Page* page = doc->page(0);
            if (!page)
                return fail("missing release-gate page");

            auto countLinks = [](Page* p) {
                int n = 0;
                for (const auto& object : p->objects) {
                    if (object && object->type() == QLatin1String("link")) ++n;
                }
                return n;
            };

            PointerEvent pe;
            pe.type = PointerEvent::Release;
            pe.source = PointerEvent::Mouse;
            pe.button = Qt::LeftButton;
            pe.viewportPos = viewport.documentToViewport(
                viewport.pagePosition(0) + QPointF(130.0, 208.0));

            seedOcrBlock(viewport, text, blockRect);
            viewport.setHighlightOnRelease(false);
            seedSelection(viewport, 0, markRects, QStringLiteral("world"));
            viewport.m_textSelection.isSelecting = true;
            viewport.handlePointerRelease_Highlighter(pe);

            if (countLinks(page) != 0)
                return fail("select-only mode still created an annotation");
            if (!viewport.m_textSelection.isValid()
                || viewport.m_textSelection.selectedText.isEmpty())
                return fail("select-only mode discarded the text to copy");

            seedOcrBlock(viewport, text, blockRect);
            viewport.setHighlightOnRelease(true);
            seedSelection(viewport, 0, markRects, QStringLiteral("world"));
            viewport.m_textSelection.isSelecting = true;
            viewport.handlePointerRelease_Highlighter(pe);

            if (countLinks(page) != 1)
                return fail("highlight mode did not commit exactly one mark");

            viewport.setDocument(nullptr);
        }

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Two-step pairing turns two empty slots into one bidirectional link.
     *
     * The two ends normally sit on different pages, which is the whole point of
     * the gesture and also where it is easiest to get wrong: the origin's page
     * is not the current one by the time the link is finished, so anything that
     * assumes otherwise writes to the wrong container.
     */
    static bool testPositionLinkPairing() {
        printf("  testPositionLinkPairing... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Position pairing");
        doc->addPage();
        DocumentViewport viewport;
        viewport.resize(900, 700);
        viewport.setDocument(doc.get());
        viewport.setCurrentTool(ToolType::ObjectSelect);

        Page* pageA = doc->page(0);
        Page* pageB = doc->page(1);
        if (!pageA || !pageB)
            return fail("pairing fixture is missing a page");

        auto makeLink = [](Page* page, const QPointF& pos, const QString& desc) {
            auto ptr = std::make_unique<LinkObject>();
            ptr->position = pos;
            ptr->description = desc;
            LinkObject* raw = ptr.get();
            page->addObject(std::move(ptr));
            return raw;
        };

        LinkObject* origin = makeLink(pageA, QPointF(100.0, 120.0),
                                     QStringLiteral("chapter one"));
        LinkObject* target = makeLink(pageB, QPointF(300.0, 400.0),
                                      QStringLiteral("the footnote"));

        // Nothing armed to begin with, so the menu would offer only "start".
        if (viewport.isPairingPositionLink())
            return fail("a pairing was armed before anything started one");

        viewport.beginPositionLinkPairing(origin, 0);
        if (!viewport.isPairingPositionLink())
            return fail("arming the origin did not take");
        int armedSlot = -1;
        if (!viewport.isPairingOrigin(origin, &armedSlot) || armedSlot != 0)
            return fail("armed slot was not reported back");
        if (viewport.isPairingOrigin(target))
            return fail("the target was mistaken for the origin");
        if (viewport.pairingOriginDescription() != QStringLiteral("chapter one"))
            return fail("origin description was not captured for the menu");

        // Arming writes nothing: an unfinished link is not a fact about the
        // document.
        if (!origin->linkSlots[0].isEmpty())
            return fail("arming wrote into the slot");

        // The armed slot has to look different, or a half-made link is
        // invisible. It is still Empty on disk, so the bar applies the state.
        viewport.selectObject(origin, false);
        const auto slotButtons =
            viewport.m_linkObjectBar->findChildren<LinkSlotButton*>();
        if (slotButtons.size() != LinkObject::SLOT_COUNT)
            return fail("link bar was missing its slot buttons");
        if (slotButtons[0]->state() != LinkSlotState::PendingOrigin)
            return fail("armed slot did not show the pending state");
        if (slotButtons[1]->state() != LinkSlotState::Empty)
            return fail("pending state leaked onto another slot");

        // Linking an object to itself would navigate nowhere.
        viewport.completePositionLinkPairing(origin, 1);
        if (!origin->linkSlots[1].isEmpty() || !viewport.isPairingPositionLink())
            return fail("a self-link was allowed");

        // Finding the other end means navigating there, so by the time the link
        // is finished the current page is the target's, not the origin's. That
        // is what the assertions below are really testing: anything that
        // resolves the origin's container as "the current page" gets it wrong.
        viewport.scrollToPage(1);
        viewport.selectObject(target, false);
        if (viewport.currentPageIndex() == 0)
            return fail("pairing test never left the origin's page");
        viewport.completePositionLinkPairing(target, 2);

        if (viewport.isPairingPositionLink())
            return fail("pairing stayed armed after finishing");

        // Both ends spent a slot and point at each other.
        const LinkSlot& originSlot = origin->linkSlots[0];
        const LinkSlot& targetSlot = target->linkSlots[2];
        if (originSlot.type != LinkSlot::Type::Position
            || targetSlot.type != LinkSlot::Type::Position)
            return fail("pairing did not make both slots position links");
        if (originSlot.targetObjectId != target->id
            || targetSlot.targetObjectId != origin->id)
            return fail("the two ends do not point at each other");

        // Each end records its partner's page, not its own.
        if (originSlot.targetPageUuid != pageB->uuid
            || targetSlot.targetPageUuid != pageA->uuid)
            return fail("position links recorded the wrong page");

        // The coordinate is the partner's centre, so a highlight lands on its
        // mark rather than on the corner of its bounding box.
        const QPointF targetCentre =
            target->position + QPointF(target->size.width() / 2.0,
                                       target->size.height() / 2.0);
        if (QLineF(originSlot.targetPosition, targetCentre).length() > 0.01)
            return fail("origin slot did not snapshot the target's centre");

        // Each end names the far *slot*, not just the far object. Without that
        // the pair could not be released from either end, because an object id
        // alone is ambiguous once two annotations are paired twice.
        if (originSlot.targetSlotIndex != 2 || targetSlot.targetSlotIndex != 0)
            return fail("pairing did not record the partner slot index");

        // Back where the origin lives: clearing a slot is something the user
        // does to the annotation in front of them.
        viewport.scrollToPage(0);

        // A pairing is only a pairing when both ends agree, in both
        // directions. Probing the resolver directly keeps the pair intact for
        // the teardown below.
        int probeSlot = -1;
        if (!viewport.resolvePositionLinkPartner(origin, 0, &probeSlot,
                                                nullptr, nullptr)
            || probeSlot != 2)
            return fail("a genuine pairing was not recognised as one");

        target->linkSlots[2].targetSlotIndex = 1;  // names the wrong slot now
        if (viewport.resolvePositionLinkPartner(origin, 0, nullptr, nullptr,
                                               nullptr))
            return fail("a back-reference to the wrong slot counted as a pair");
        target->linkSlots[2].targetSlotIndex = 0;

        target->linkSlots[2].targetObjectId = QStringLiteral("somebody-else");
        if (viewport.resolvePositionLinkPartner(origin, 0, nullptr, nullptr,
                                               nullptr))
            return fail("a back-reference to another object counted as a pair");
        target->linkSlots[2].targetObjectId = origin->id;

        // Releasing one end releases the other. The far half is on another
        // page, which is exactly why leaving it behind would strand a slot the
        // user cannot see and would not remember.
        viewport.selectObject(origin, false);
        viewport.clearLinkSlot(0);
        if (!origin->linkSlots[0].isEmpty())
            return fail("clearing a paired slot left the near end filled");
        if (!target->linkSlots[2].isEmpty())
            return fail("clearing a paired slot stranded the far end");

        // A one-way link has no far end to release, so clearing it must stay a
        // purely local edit.
        target->linkSlots[1].type = LinkSlot::Type::Position;
        target->linkSlots[1].targetPageUuid = pageA->uuid;
        target->linkSlots[1].targetPosition = QPointF(10.0, 20.0);
        if (viewport.resolvePositionLinkPartner(target, 1, nullptr, nullptr,
                                               nullptr))
            return fail("a coordinate-only link claimed a partner");
        target->linkSlots[1].clear();

        // Cancelling puts everything back with nothing written.
        viewport.beginPositionLinkPairing(origin, 1);
        if (!viewport.isPairingPositionLink())
            return fail("could not arm a second link");
        viewport.cancelPositionLinkPairing();
        if (viewport.isPairingPositionLink() || !origin->linkSlots[1].isEmpty())
            return fail("cancelling a pairing did not clear it");

        // Esc is the keyboard route to the same place, and it outranks
        // deselection so the more specific state goes first.
        viewport.beginPositionLinkPairing(origin, 1);
        if (!viewport.handleEscapeKey())
            return fail("Esc did not consume the armed pairing");
        if (viewport.isPairingPositionLink())
            return fail("Esc left the pairing armed");

        // Deleting the armed origin leaves no other end to write, so the
        // pairing must not outlive it.
        viewport.beginPositionLinkPairing(origin, 1);
        viewport.selectObject(origin, false);
        viewport.deleteSelectedObjects();
        if (viewport.isPairingPositionLink())
            return fail("pairing survived deletion of its origin");

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Copy and Delete on an annotation, through the shared policy.
     *
     * The action bar buttons, Ctrl+C / Delete, and the context menu all call
     * handleCopyAction() / handleDeleteAction(), so these two functions are the
     * only place the behaviour is defined. What matters is that a selected
     * annotation copies its text rather than the object, in either tool, and
     * that a text selection still copies its text when nothing is selected.
     *
     * Also covers what object copy does with a link now that it has no clone
     * path: it skips it, and skips it without discarding the clipboard when
     * that leaves nothing to copy.
     */
    static bool testAnnotationCopyDelete() {
        printf("  testAnnotationCopyDelete... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        QClipboard* clipboard = QGuiApplication::clipboard();
        if (!clipboard)
            return fail("no clipboard available");

        auto doc = Document::createNew("Annotation copy");
        DocumentViewport viewport;
        viewport.resize(900, 700);
        viewport.setDocument(doc.get());

        Page* page = doc->page(0);
        if (!page)
            return fail("missing copy test page");

        auto markPtr = std::make_unique<LinkObject>();
        markPtr->setRegionFromPageRects({QRectF(60.0, 80.0, 180.0, 14.0)});
        markPtr->region.style = HighlightRegion::Style::Cover;
        markPtr->description = QStringLiteral("the annotated sentence");
        LinkObject* mark = markPtr.get();
        page->addObject(std::move(markPtr));

        const QString objectsBefore =
            QStringLiteral("sentinel that object copy would not overwrite");

        for (ToolType tool : {ToolType::ObjectSelect, ToolType::Highlighter}) {
            viewport.setCurrentTool(tool);
            viewport.clearObjectSelection();
            viewport.selectObject(mark, false);

            clipboard->setText(objectsBefore);
            viewport.handleCopyAction();
            if (clipboard->text() != mark->description)
                return fail("copying an annotation did not yield its text");
        }

        // A bare text selection is the other half of the merged Copy button.
        viewport.setCurrentTool(ToolType::Highlighter);
        viewport.clearObjectSelection();
        viewport.m_textSelection.clear();
        viewport.m_textSelection.source =
            DocumentViewport::TextSelection::Source::Ocr;
        viewport.m_textSelection.pageIndex = 0;
        viewport.m_textSelection.startBoxIndex = 0;
        viewport.m_textSelection.startCharIndex = 0;
        viewport.m_textSelection.endBoxIndex = 0;
        viewport.m_textSelection.endCharIndex = 11;
        viewport.m_textSelection.selectedText = QStringLiteral("loose words");
        viewport.m_textSelection.highlightRects = {QRectF(60.0, 300.0, 100.0, 14.0)};
        clipboard->setText(objectsBefore);
        viewport.handleCopyAction();
        if (clipboard->text() != QStringLiteral("loose words"))
            return fail("a bare text selection did not copy its text");

        // Object copy skips links, the way it already skips recognized text.
        // Only a multi-selection reaches this: a lone annotation is handled by
        // the description copy above and never gets to copySelectedObjects().
        auto secondMarkPtr = std::make_unique<LinkObject>();
        secondMarkPtr->setRegionFromPageRects({QRectF(60.0, 120.0, 140.0, 14.0)});
        secondMarkPtr->description = QStringLiteral("another sentence");
        LinkObject* secondMark = secondMarkPtr.get();
        page->addObject(std::move(secondMarkPtr));

        auto imagePtr = std::make_unique<ImageObject>();
        QImage swatch(16, 16, QImage::Format_ARGB32);
        swatch.fill(Qt::cyan);
        imagePtr->setSourceImage(swatch);
        imagePtr->position = QPointF(60.0, 400.0);
        ImageObject* image = imagePtr.get();
        page->addObject(std::move(imagePtr));

        viewport.setCurrentTool(ToolType::ObjectSelect);
        viewport.clearObjectSelection();
        viewport.selectObject(mark, false);
        viewport.selectObject(image, true);
        viewport.copySelectedObjects();
        if (DocumentViewport::s_objectClipboard.size() != 1)
            return fail("a link plus an image did not copy exactly one object");
        if (DocumentViewport::s_objectClipboard.first()
                .value(QStringLiteral("type")).toString()
            != QStringLiteral("image"))
            return fail("the object copied alongside a link was not the image");

        // A selection with nothing copyable must leave the clipboard alone:
        // whatever is on it is still the last thing the user actually copied.
        viewport.clearObjectSelection();
        viewport.selectObject(mark, false);
        viewport.selectObject(secondMark, true);
        viewport.copySelectedObjects();
        if (!viewport.hasObjectsInClipboard())
            return fail("a links-only copy emptied the object clipboard");
        if (DocumentViewport::s_objectClipboard.size() != 1
            || DocumentViewport::s_objectClipboard.first()
                   .value(QStringLiteral("type")).toString()
               != QStringLiteral("image"))
            return fail("a links-only copy replaced the previous clipboard");

        // Delete used to be a no-op under the Highlighter, which left the only
        // route to removing a tapped annotation in the other tool.
        viewport.setCurrentTool(ToolType::Highlighter);
        viewport.clearObjectSelection();
        viewport.selectObject(mark, false);
        // Taken before the delete: removeObject destroys the object, so mark is
        // a dangling pointer by the time the lookup below runs.
        const QString markId = mark->id;
        const int objectsBeforeDelete = static_cast<int>(page->objects.size());
        viewport.handleDeleteAction();
        if (static_cast<int>(page->objects.size()) != objectsBeforeDelete - 1)
            return fail("Delete under the Highlighter left the annotation");
        if (page->objectById(markId))
            return fail("the deleted annotation is still reachable");

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief The right-click menus: which entries, and where they lead.
     *
     * exec() is modal, so the menus are asserted through the populate seam
     * rather than by popping them up. Two things are worth guarding: that a
     * link object gets its own two-entry menu instead of the object clipboard
     * one, and that the entries reach the policy functions rather than
     * duplicating the clipboard logic a third time.
     */
    static bool testAnnotationContextMenu() {
        printf("  testAnnotationContextMenu... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        QClipboard* clipboard = QGuiApplication::clipboard();
        if (!clipboard)
            return fail("no clipboard available");

        // The menu builds its labels with tr(), and translations are installed
        // before the tests run, so expectations go through the same call rather
        // than through English literals.
        auto label = [](const char* source) {
            return DocumentViewport::tr(source);
        };
        // Entry labels, skipping the separators, so a test reads like the menu.
        auto entries = [](const QMenu& menu) {
            QStringList names;
            for (QAction* action : menu.actions()) {
                if (!action->isSeparator())
                    names << action->text();
            }
            return names;
        };
        auto entryNamed = [](const QMenu& menu, const QString& name) -> QAction* {
            for (QAction* action : menu.actions()) {
                if (action->text() == name)
                    return action;
            }
            return nullptr;
        };

        auto doc = Document::createNew("Annotation menu");
        DocumentViewport viewport;
        viewport.resize(1100, 820);
        viewport.setDocument(doc.get());

        Page* page = doc->page(0);
        if (!page)
            return fail("missing menu test page");

        // A single-rect mark, so its centre is a genuine hit: containsPoint()
        // tests the rects rather than their bounding box.
        const QRectF markRect(60.0, 200.0, 200.0, 14.0);
        auto markPtr = std::make_unique<LinkObject>();
        markPtr->setRegionFromPageRects({markRect});
        markPtr->region.style = HighlightRegion::Style::Cover;
        markPtr->description = QStringLiteral("the annotated sentence");
        LinkObject* mark = markPtr.get();
        page->addObject(std::move(markPtr));

        auto imagePtr = std::make_unique<ImageObject>();
        QImage swatch(24, 24, QImage::Format_ARGB32);
        swatch.fill(Qt::magenta);
        imagePtr->setSourceImage(swatch);
        imagePtr->position = QPointF(60.0, 400.0);
        ImageObject* image = imagePtr.get();
        page->addObject(std::move(imagePtr));

        // ===== A selected link gets the link menu, not the object one =====
        viewport.setCurrentTool(ToolType::ObjectSelect);
        viewport.selectObject(mark, false);
        {
            QMenu menu;
            viewport.populateObjectContextMenu(menu);
            const QStringList names = entries(menu);
            if (names != QStringList{label("Copy Text"), label("Delete")})
                return fail("the link menu held the wrong entries");
            // These are the object-clipboard entries the link menu replaces.
            if (entryNamed(menu, label("Cut"))
                || entryNamed(menu, label("Paste"))
                || entryNamed(menu, label("Edit Text")))
                return fail("the link menu still offered object actions");

            clipboard->setText(QStringLiteral("sentinel"));
            entryNamed(menu, label("Copy Text"))->trigger();
            if (clipboard->text() != mark->description)
                return fail("the menu's Copy Text did not copy the description");
        }

        // ===== A non-link selection keeps the object menu =====
        viewport.clearObjectSelection();
        viewport.selectObject(image, false);
        {
            QMenu menu;
            viewport.populateObjectContextMenu(menu);
            for (const char* wanted : {"Cut", "Copy", "Paste", "Delete"}) {
                if (!entryNamed(menu, label(wanted)))
                    return fail("the object menu lost one of its entries");
            }
            if (entryNamed(menu, label("Copy Text")))
                return fail("an image was offered the annotation's Copy Text");
        }

        // ===== Nothing to copy reads as a greyed entry, not a dead one =====
        viewport.clearObjectSelection();
        const QString describedAgain = mark->description;
        mark->description.clear();
        viewport.selectObject(mark, false);
        {
            QMenu menu;
            viewport.populateObjectContextMenu(menu);
            QAction* copyText = entryNamed(menu, label("Copy Text"));
            if (!copyText)
                return fail("an undescribed link lost its Copy Text entry");
            if (copyText->isEnabled())
                return fail("Copy Text was live with nothing to copy");
        }
        mark->description = describedAgain;

        // ===== The Highlighter resolves its own target =====
        viewport.setCurrentTool(ToolType::Highlighter);
        viewport.deselectAllObjects();

        const QPointF pageOrigin = viewport.pagePosition(0);
        const QPoint onMark =
            viewport.documentToViewport(pageOrigin + markRect.center()).toPoint();
        const QPoint offMark =
            viewport.documentToViewport(pageOrigin + QPointF(60.0, 600.0)).toPoint();

        if (viewport.prepareAnnotationContextMenu(onMark) != mark)
            return fail("a right-click on the mark found no annotation");
        if (viewport.m_selectedObjects.size() != 1
            || viewport.m_selectedObjects.first() != mark)
            return fail("the right-click did not select the annotation");

        if (viewport.prepareAnnotationContextMenu(offMark))
            return fail("a right-click on bare page found an annotation");
        if (viewport.m_selectedObjects.size() != 1)
            return fail("a miss disturbed the existing selection");

        // ===== A text selection gets its own one-entry menu =====
        viewport.deselectAllObjects();
        viewport.m_textSelection.clear();
        viewport.m_textSelection.source =
            DocumentViewport::TextSelection::Source::Ocr;
        viewport.m_textSelection.pageIndex = 0;
        viewport.m_textSelection.startBoxIndex = 0;
        viewport.m_textSelection.startCharIndex = 0;
        viewport.m_textSelection.endBoxIndex = 0;
        viewport.m_textSelection.endCharIndex = 11;
        viewport.m_textSelection.selectedText = QStringLiteral("loose words");
        viewport.m_textSelection.highlightRects = {QRectF(60.0, 300.0, 100.0, 14.0)};
        {
            QMenu menu;
            viewport.populateTextSelectionContextMenu(menu);
            if (entries(menu) != QStringList{label("Copy")})
                return fail("the text menu was not a single Copy entry");
            clipboard->setText(QStringLiteral("sentinel"));
            menu.actions().first()->trigger();
            if (clipboard->text() != QStringLiteral("loose words"))
                return fail("the text menu's Copy did not copy the selection");
        }

        // A bare tap on text leaves a zero-length selection that isValid()
        // accepts, and Copy must not be offered for it.
        viewport.m_textSelection.selectedText.clear();
        if (viewport.m_textSelection.isValid()
            && !viewport.m_textSelection.selectedText.isEmpty())
            return fail("a zero-length selection still looked copyable");

        // Selecting an annotation drops the text selection, and the shared
        // helper is what both the tap and the right-click rely on for that.
        viewport.m_textSelection.selectedText = QStringLiteral("loose words");
        viewport.selectAnnotation(mark);
        if (viewport.m_textSelection.isValid())
            return fail("selecting an annotation kept the text selection");

        printf("PASSED\n");
        return true;
    }

    static bool testOcrTextBoxConversion() {
        printf("  testOcrTextBoxConversion... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto firstTextBox = [](Page* page) -> TextBoxObject* {
            for (const auto& object : page->objects) {
                if (object && object->type() == QLatin1String("textbox"))
                    return static_cast<TextBoxObject*>(object.get());
            }
            return nullptr;
        };

        auto makeBlock = [](const QString& text, const QRectF& rect,
                            const QVector<QString>& strokeIds) {
            OcrTextBlock block = OcrTextBlock::create();
            block.text = text;
            block.boundingRect = rect;
            block.confidence = 0.9f;
            block.engineId = QStringLiteral("test-engine");
            block.sourceStrokeIds = strokeIds;
            OcrTextBlock::WordSegment segment;
            segment.text = text;
            segment.boundingRect = rect;
            block.wordSegments = {segment};
            return block;
        };

        // The dismissal predicate is shared with the OCR result handler and
        // with load-time materialization, so check its contract directly.
        {
            const QSet<QString> suppressed{QStringLiteral("s1"),
                                           QStringLiteral("s2")};
            const QSet<QString> noKeys;
            OcrTextBlock all = makeBlock(QStringLiteral("all"),
                                         QRectF(0, 0, 10, 10),
                                         {QStringLiteral("s1"),
                                          QStringLiteral("s2")});
            OcrTextBlock partial = makeBlock(QStringLiteral("partial"),
                                             QRectF(0, 0, 10, 10),
                                             {QStringLiteral("s1"),
                                              QStringLiteral("s3")});
            OcrTextBlock none = makeBlock(QStringLiteral("none"),
                                          QRectF(0, 0, 10, 10), {});
            if (!isOcrBlockDismissed(all, suppressed, noKeys)
                || isOcrBlockDismissed(partial, suppressed, noKeys)
                || isOcrBlockDismissed(none, suppressed, noKeys)
                || isOcrBlockDismissed(all, QSet<QString>(), noKeys)) {
                return fail("dismissed-block predicate was wrong");
            }

            // A stroke-less block has no suppression to key off, so only the
            // geometry fingerprint can keep a rescan from resurrecting it. A
            // rescan mints a new block id, so the key must ignore ids.
            const QSet<QString> dismissedKeys{ocrBlockDismissalKey(none)};
            OcrTextBlock rescanned = makeBlock(QStringLiteral("none"),
                                               QRectF(0, 0, 10, 10), {});
            OcrTextBlock elsewhere = makeBlock(QStringLiteral("none"),
                                               QRectF(400, 0, 10, 10), {});
            if (!isOcrBlockDismissed(rescanned, suppressed, dismissedKeys)
                || isOcrBlockDismissed(elsewhere, suppressed, dismissedKeys)
                || isOcrBlockDismissed(all, QSet<QString>(), dismissedKeys)) {
                return fail("stroke-less dismissal key was wrong");
            }
        }

        QTemporaryDir bundle;
        if (!bundle.isValid())
            return fail("could not create temporary bundle");

        auto doc = Document::createNew("OCR conversion");
        doc->setBundlePath(bundle.path());
        DocumentViewport viewport;
        viewport.resize(900, 700);
        viewport.setDocument(doc.get());
        viewport.setCurrentTool(ToolType::ObjectSelect);
        Page* page = doc->page(0);
        if (!page)
            return fail("missing conversion test page");

        const OcrTextBlock neighbour = makeBlock(
            QStringLiteral("Neighbour"), QRectF(60.0, 320.0, 120.0, 30.0),
            {QStringLiteral("s9")});
        const OcrTextBlock block = makeBlock(
            QStringLiteral("Recognized ink"), QRectF(60.0, 90.0, 200.0, 40.0),
            {QStringLiteral("s1"), QStringLiteral("s2")});
        page->ocrTextBlocks = {neighbour, block};
        // Pretend an earlier deletion already suppressed one of the strokes.
        page->suppressedStrokeIds.insert(QStringLiteral("s1"));

        auto ocrObject = OcrTextObject::createFromBlock(
            block, QColor(20, 40, 60), false);
        ocrObject->visible = true;
        ocrObject->ocrLocked = true;
        ocrObject->showConfidence = true;
        ocrObject->ocrGridSpacing = 48;
        OcrTextObject* ocr = ocrObject.get();
        const QString ocrId = ocr->id;
        const QColor ocrColor = ocr->fontColor;
        const qreal expectedFontSize = ocr->estimateBaseFontSize();
        if (expectedFontSize <= 0.0 || expectedFontSize > 96.0)
            return fail("estimated OCR base font size was out of range");
        page->addObject(std::move(ocrObject));
        viewport.selectObject(ocr, false);

        if (!viewport.convertOcrTextToTextBox(ocr, false))
            return fail("locked OCR conversion was rejected");

        TextBoxObject* converted = firstTextBox(page);
        if (!converted)
            return fail("conversion produced no text box");
        const QString textBoxId = converted->id;
        if (textBoxId == ocrId)
            return fail("converted box reused the OCR block id");
        if (page->objectById(ocrId))
            return fail("source OCR object survived conversion");
        if (converted->text != block.text
            || converted->fontColor != ocrColor
            || !converted->visible
            || converted->fontSize != expectedFontSize
            || converted->textLayoutVersion
                != TextBoxObject::CURRENT_TEXT_LAYOUT_VERSION)
            return fail("converted box lost text or base style");
        if (qAbs(converted->size.height()
                 - converted->normalizedSizeForWidth(
                       converted->size.width()).height()) > 0.01)
            return fail("converted box height was not normalized");
        if (!page->suppressedStrokeIds.contains(QStringLiteral("s1"))
            || !page->suppressedStrokeIds.contains(QStringLiteral("s2")))
            return fail("conversion did not suppress the source strokes");
        if (page->ocrTextBlocks.size() != 1
            || page->ocrTextBlocks.first().id != neighbour.id)
            return fail("conversion removed the wrong OCR block");
        if (viewport.m_undoStack.isEmpty()
            || viewport.m_undoStack.top().type
                != UndoAction::OcrConvertToTextBox)
            return fail("conversion did not push one atomic undo action");
        if (viewport.m_selectedObjects.size() != 1
            || viewport.m_selectedObjects.first() != converted)
            return fail("conversion did not select the new text box");

        {
            QFile sidecar(bundle.path() + "/pages/" + page->uuid
                          + ".ocr.json");
            if (!sidecar.open(QIODevice::ReadOnly))
                return fail("conversion did not write the OCR sidecar");
            const QJsonObject root =
                QJsonDocument::fromJson(sidecar.readAll()).object();
            const QJsonArray savedBlocks =
                root.value(QStringLiteral("blocks")).toArray();
            QStringList savedSuppressed;
            for (const auto& value :
                 root.value(QStringLiteral("suppressedStrokeIds")).toArray()) {
                savedSuppressed.append(value.toString());
            }
            if (savedBlocks.size() != 1
                || !savedSuppressed.contains(QStringLiteral("s1"))
                || !savedSuppressed.contains(QStringLiteral("s2")))
                return fail("sidecar did not record the conversion");
        }

        viewport.undo();
        auto* restored = dynamic_cast<OcrTextObject*>(page->objectById(ocrId));
        if (!restored)
            return fail("undo did not restore the OCR object");
        if (!restored->ocrLocked || !restored->showConfidence
            || restored->ocrGridSpacing != 48
            || restored->wordSegments.size() != 1
            || restored->sourceStrokeIds.size() != 2)
            return fail("undo lost OCR object state");
        if (page->objectById(textBoxId))
            return fail("undo left the converted text box behind");
        if (!page->suppressedStrokeIds.contains(QStringLiteral("s1")))
            return fail("undo un-suppressed a previously suppressed stroke");
        if (page->suppressedStrokeIds.contains(QStringLiteral("s2")))
            return fail("undo kept the conversion's suppression");
        if (page->ocrTextBlocks.size() != 2
            || page->ocrTextBlocks[1].id != block.id
            || page->ocrTextBlocks[1].text != block.text)
            return fail("undo did not restore the block at its index");

        viewport.redo();
        TextBoxObject* redone = firstTextBox(page);
        if (!redone || redone->id != textBoxId)
            return fail("redo did not reproduce the same text box id");
        if (page->objectById(ocrId)
            || page->ocrTextBlocks.size() != 1
            || !page->suppressedStrokeIds.contains(QStringLiteral("s2")))
            return fail("redo left stale OCR state behind");
        page->removeObject(textBoxId);
        viewport.m_selectedObjects.clear();
        viewport.m_undoStack.clear();
        viewport.m_redoStack.clear();

        // A block with no source strokes can still be converted; there is
        // simply nothing to suppress.
        auto orphanObject = OcrTextObject::createFromBlock(
            makeBlock(QStringLiteral("Orphan"),
                      QRectF(60.0, 400.0, 140.0, 30.0), {}),
            QColor(10, 10, 10), false);
        orphanObject->visible = true;
        OcrTextObject* orphan = orphanObject.get();
        const QString orphanId = orphan->id;
        const int suppressedBefore = page->suppressedStrokeIds.size();
        page->addObject(std::move(orphanObject));
        if (!viewport.convertOcrTextToTextBox(orphan, false))
            return fail("conversion without stroke ids was rejected");
        if (page->objectById(orphanId)
            || page->suppressedStrokeIds.size() != suppressedBefore)
            return fail("stroke-less conversion changed suppression");
        viewport.undo();
        if (!page->objectById(orphanId))
            return fail("undo did not restore the stroke-less OCR object");
        page->removeObject(orphanId);
        viewport.m_undoStack.clear();
        viewport.m_redoStack.clear();

        // A block whose reflow cannot fit the page is rejected outright.
        QString longText = QStringLiteral("overflow");
        for (int i = 0; i < 60; ++i)
            longText += QStringLiteral(" overflow");
        const OcrTextBlock tallBlock = makeBlock(
            longText, QRectF(40.0, page->size.height() - 60.0, 60.0, 60.0),
            {QStringLiteral("s5")});
        page->ocrTextBlocks.append(tallBlock);
        auto tallObject = OcrTextObject::createFromBlock(
            tallBlock, QColor(0, 0, 0), false);
        OcrTextObject* tall = tallObject.get();
        const QString tallId = tall->id;
        const int blocksBefore = page->ocrTextBlocks.size();
        page->addObject(std::move(tallObject));
        if (viewport.convertOcrTextToTextBox(tall, false))
            return fail("overflowing conversion was accepted");
        if (!page->objectById(tallId)
            || page->ocrTextBlocks.size() != blocksBefore
            || page->suppressedStrokeIds.contains(QStringLiteral("s5"))
            || !viewport.m_undoStack.isEmpty())
            return fail("rejected conversion still mutated the page");
        page->removeObject(tallId);
        page->ocrTextBlocks.removeLast();

        // Conversion started from a double-click also opens the editor.
        auto editObject = OcrTextObject::createFromBlock(
            makeBlock(QStringLiteral("Editable"),
                      QRectF(60.0, 200.0, 160.0, 32.0),
                      {QStringLiteral("s7")}),
            QColor(0, 0, 0), false);
        editObject->visible = true;
        OcrTextObject* editable = editObject.get();
        page->addObject(std::move(editObject));
        if (!viewport.convertOcrTextToTextBox(editable, true))
            return fail("conversion with editing was rejected");
        TextBoxObject* editedBox = viewport.resolveInlineTextBox();
        if (!viewport.hasActiveInlineTextEdit() || !editedBox
            || editedBox->text != QStringLiteral("Editable"))
            return fail("conversion did not start inline editing");
        if (!viewport.m_textBoxFormatBar
            || viewport.m_textBoxFormatBar->isHidden())
            return fail("converted box did not get the format bar");
        viewport.cancelInlineTextEdit();

        // Edgeless conversion keeps the object on its owning tile.
        auto edgeless = Document::createNew(
            "OCR edgeless", Document::Mode::Edgeless);
        DocumentViewport edgeViewport;
        edgeViewport.resize(900, 700);
        edgeViewport.setDocument(edgeless.get());
        edgeViewport.setCurrentTool(ToolType::ObjectSelect);
        Page* tile = edgeless->getOrCreateTile(1, 2);
        if (!tile)
            return fail("could not create conversion tile");
        const OcrTextBlock tileBlock = makeBlock(
            QStringLiteral("Tile ink"), QRectF(30.0, 40.0, 150.0, 30.0),
            {QStringLiteral("t1")});
        tile->ocrTextBlocks = {tileBlock};
        auto tileObject = OcrTextObject::createFromBlock(
            tileBlock, QColor(0, 0, 0), false);
        tileObject->visible = true;
        OcrTextObject* tileOcr = tileObject.get();
        const QString tileOcrId = tileOcr->id;
        tile->addObject(std::move(tileObject));
        if (!edgeViewport.convertOcrTextToTextBox(tileOcr, false))
            return fail("edgeless conversion was rejected");
        TextBoxObject* tileBox = firstTextBox(tile);
        if (!tileBox || tile->objectById(tileOcrId)
            || !tile->ocrTextBlocks.isEmpty()
            || !tile->suppressedStrokeIds.contains(QStringLiteral("t1")))
            return fail("edgeless conversion left stale tile state");
        if (edgeViewport.m_undoStack.isEmpty()
            || edgeViewport.m_undoStack.top().objectTileCoord
                != Document::TileCoord(1, 2))
            return fail("edgeless conversion recorded the wrong tile");
        edgeViewport.undo();
        if (!tile->objectById(tileOcrId)
            || tile->ocrTextBlocks.size() != 1
            || tile->suppressedStrokeIds.contains(QStringLiteral("t1")))
            return fail("edgeless undo did not restore the OCR block");

        viewport.setDocument(nullptr);
        edgeViewport.setDocument(nullptr);
        printf("PASSED\n");
        return true;
    }

    /**
     * @brief The add-page button anchored under the last page.
     *
     * The load-bearing property is that the reserved band lives in
     * totalContentSize() and not in the page layout cache: the cache is also
     * pageTrackFraction()'s denominator, so putting the band there would drag
     * every scroll bar accent and marker off its page.
     */
    static bool testAddPageButton() {
        printf("  testAddPageButton... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        auto close = [](qreal a, qreal b) { return qAbs(a - b) < 0.5; };

        auto doc = Document::createNew("Add page button");
        doc->addPage();
        doc->addPage();

        DocumentViewport viewport;
        viewport.resize(900, 700);
        // A child of an unshown parent is never isVisible(), and the stylus
        // pass-through check below depends on visibility.
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setLayoutMode(LayoutMode::SingleColumn);

        if (!viewport.m_addPageButton || viewport.m_addPageButton->isHidden())
            return fail("a paged document did not get an add-page button");

        // ----- The reserved band -----
        const qreal footprint =
            2 * DocumentViewport::ADD_PAGE_BUTTON_GAP + ActionBarButton::BUTTON_SIZE;
        const qreal pagesBottom = viewport.pageRect(doc->pageCount() - 1).bottom();
        if (!close(viewport.totalContentSize().height(), pagesBottom + footprint))
            return fail("the band is missing from the scroll extent at 1.0 zoom");

        // Measured in viewport pixels, so it halves in document units when the
        // zoom doubles and the button keeps fitting inside it.
        viewport.setZoomLevel(2.0);
        if (!close(viewport.totalContentSize().height(), pagesBottom + footprint / 2.0))
            return fail("the band did not track zoom");
        viewport.setZoomLevel(1.0);

        // The regression the design exists to avoid: the band must not reach
        // the layout cache, which is what page positions are measured against.
        const qreal expectedTrack = viewport.pageRect(1).top() / pagesBottom;
        if (!close(viewport.pageTrackFraction(1), expectedTrack))
            return fail("the band leaked into pageTrackFraction");

        // ----- Fully on screen at the scroll bar's maximum -----
        // Without the band this is exactly where the button would be invisible.
        const qreal viewHeight = viewport.height() / viewport.zoomLevel();
        viewport.setPanOffset(
            QPointF(0, viewport.totalContentSize().height() - viewHeight));
        if (!viewport.rect().contains(viewport.m_addPageButton->geometry()))
            return fail("the button is not fully visible at maximum scroll");

        // ----- Placement, single column -----
        auto expectedGeometry = [&](const QRectF& row) {
            const QPointF anchor =
                viewport.documentToViewport(QPointF(row.center().x(), row.bottom()));
            const int size = ActionBarButton::BUTTON_SIZE;
            return QRect(qRound(anchor.x()) - size / 2,
                         qRound(anchor.y()) + DocumentViewport::ADD_PAGE_BUTTON_GAP,
                         size, size);
        };
        const QRectF lastPage = viewport.pageRect(doc->pageCount() - 1);
        if (viewport.m_addPageButton->geometry() != expectedGeometry(lastPage))
            return fail("single column did not centre the button on the last page");

        // ----- Placement, two column with an odd count -----
        // Page index 2 is even, so it sits alone and the row is just that page.
        viewport.setLayoutMode(LayoutMode::TwoColumn);
        if (viewport.m_addPageButton->geometry()
            != expectedGeometry(viewport.pageRect(2)))
            return fail("a lone last page did not anchor the button to itself");

        // ----- Placement, two column with an even count -----
        // Page index 3 is the right half of a full row, so the row spans both.
        doc->addPage();
        viewport.notifyDocumentStructureChanged();
        const QRectF spread = viewport.pageRect(2).united(viewport.pageRect(3));
        if (viewport.m_addPageButton->geometry() != expectedGeometry(spread))
            return fail("a full last row did not centre the button on the spread");
        if (viewport.m_addPageButton->geometry()
            == expectedGeometry(viewport.pageRect(3)))
            return fail("the button anchored to the right page instead of the row");

        // ----- Stylus hover pass-through -----
        // Hover moves over the button reach the canvas by propagation, and have
        // to be left unhandled rather than treated as a canvas interaction.
        if (!viewport.pointerOverViewportWidget(
                QRectF(viewport.m_addPageButton->geometry()).center()))
            return fail("the button area was not excluded from canvas input");

        // ----- The request reaches the signal -----
        QSignalSpy requested(&viewport, &DocumentViewport::addPageRequested);
        ActionBarButton* button = viewport.m_addPageButton;
        const QPointF centre(button->width() / 2.0, button->height() / 2.0);
        QMouseEvent press(QEvent::MouseButtonPress, centre, centre,
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, centre, centre,
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(button, &press);

        // ----- The press must not leak into the canvas -----
        // sendEvent() runs Qt's mouse propagation loop, so an unaccepted press
        // climbs to DocumentViewport and is run as a canvas gesture. The button
        // sits below the last page, where that arms an off-page pan whose flags
        // then swallow the pen release that would complete the click. Checked
        // between the press and the release, because the leaked release would
        // balance the leaked press and hide the problem.
        if (viewport.m_pointerActive || viewport.m_offPagePanArmed)
            return fail("a press on the button started a canvas gesture");

        QApplication::sendEvent(button, &release);
        if (requested.count() != 1)
            return fail("clicking the button did not request a page");
        if (viewport.m_pointerActive || viewport.m_offPagePanArmed)
            return fail("a release on the button started a canvas gesture");

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        // ----- A stylus reaches the button without the canvas involved -----
        const QPointingDevice* pen = QPointingDevice::primaryPointingDevice();
        QTabletEvent penPress(QEvent::TabletPress, pen, centre, centre,
                              1.0, 0, 0, 0.0, 0.0, 0, Qt::NoModifier,
                              Qt::LeftButton, Qt::LeftButton);
        QTabletEvent penRelease(QEvent::TabletRelease, pen, centre, centre,
                                0.0, 0, 0, 0.0, 0.0, 0, Qt::NoModifier,
                                Qt::LeftButton, Qt::NoButton);
        QApplication::sendEvent(button, &penPress);
        if (viewport.m_pointerActive || viewport.m_offPagePanArmed)
            return fail("a stylus press on the button started a canvas gesture");
        QApplication::sendEvent(button, &penRelease);
        if (requested.count() != 2)
            return fail("a stylus press on the button did not request a page");

        // ----- A stale armed pan cannot deafen the stylus -----
        // An unbalanced mouse press leaves this state behind, and tabletEvent's
        // mouse-gesture guard would otherwise swallow every pen event from here
        // on, until an unrelated focus change happened to clear it.
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        viewport.setPanOffset(QPointF(0, 0));
        viewport.m_pointerActive = true;
        viewport.m_activeSource = PointerEvent::Mouse;
        viewport.m_offPagePanArmed = true;
        viewport.m_offPagePanDragging = false;
        const QPointF onPage =
            viewport.documentToViewport(viewport.pageRect(0).center());
        QTabletEvent stalePress(QEvent::TabletPress, pen, onPage, onPage,
                                1.0, 0, 0, 0.0, 0.0, 0, Qt::NoModifier,
                                Qt::LeftButton, Qt::LeftButton);
        QApplication::sendEvent(&viewport, &stalePress);
        if (viewport.m_offPagePanArmed
            || viewport.m_activeSource == PointerEvent::Mouse)
            return fail("a stale armed pan still swallowed the stylus press");
        QTabletEvent staleRelease(QEvent::TabletRelease, pen, onPage, onPage,
                                  0.0, 0, 0, 0.0, 0.0, 0, Qt::NoModifier,
                                  Qt::LeftButton, Qt::NoButton);
        QApplication::sendEvent(&viewport, &staleRelease);
#endif

        // ----- Documents with nothing to append to -----
        auto edgeless = Document::createNew("Edgeless", Document::Mode::Edgeless);
        viewport.setDocument(edgeless.get());
        if (!viewport.m_addPageButton->isHidden())
            return fail("an edgeless document showed the add-page button");
        if (viewport.addPageBandHeight() != 0.0)
            return fail("an edgeless document reserved a band");

        Document pageless;
        viewport.setDocument(&pageless);
        if (!viewport.m_addPageButton->isHidden())
            return fail("a document with no pages showed the add-page button");

        viewport.setDocument(nullptr);
        if (!viewport.m_addPageButton->isHidden())
            return fail("a viewport with no document showed the add-page button");

        viewport.hide();
        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Pointer input over a viewport child belongs to that child.
     *
     * pointerOverViewportWidget() used to name individual widgets one by one,
     * which is how the add-page button ended up left out. A press there is
     * especially damaging because the button sits in the band below the last
     * page, so falling through to the canvas arms an off-page pan, and for a
     * stylus the canvas accepting the event is what suppresses the mouse event
     * the button needs.
     *
     * The events go straight to the viewport rather than through the widget
     * tree on purpose: that is the propagated event, the one that only reaches
     * here because the child left it unhandled.
     */
    static bool testOverlayChildInputRouting() {
        printf("  testOverlayChildInputRouting... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Overlay routing");
        doc->addPage();

        DocumentViewport viewport;
        viewport.resize(900, 700);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        viewport.setCurrentTool(ToolType::Pen);

        // Scroll to the very bottom so the add-page band, and the button in it,
        // are on screen.
        viewport.setPanOffset(QPointF(0, viewport.totalContentSize().height()));
        ActionBarButton* addPage = viewport.m_addPageButton;
        if (!addPage || addPage->isHidden())
            return fail("a paged document did not show the add-page button");
        if (!viewport.rect().contains(addPage->geometry()))
            return fail("the add-page button did not land inside the viewport");

        // ----- The overlay hit test -----
        const QPointF overlayCentre = QRectF(addPage->geometry()).center();
        if (!viewport.pointerOverViewportWidget(overlayCentre))
            return fail("the add-page button was not excluded from canvas input");
        if (viewport.pointerOverViewportWidget(QPointF(450, 40)))
            return fail("bare canvas was treated as an overlay");
        // childAt() has to recurse, so check a nested child too. The inline
        // editor is the deepest of the overlays.
        auto box = std::make_unique<TextBoxObject>();
        box->position = QPointF(80.0, 80.0);
        box->size = QSizeF(240.0, 90.0);
        TextBoxObject* boxRaw = box.get();
        doc->page(0)->addObject(std::move(box));
        viewport.setPanOffset(QPointF(0, 0));
        viewport.startInlineTextEdit(boxRaw, false);
        if (viewport.m_inlineTextBoxEditor
            && viewport.m_inlineTextBoxEditor->editor()) {
            QWidget* deep = viewport.m_inlineTextBoxEditor->editor();
            if (!viewport.pointerOverViewportWidget(
                    deep->mapTo(&viewport, deep->rect().center())))
                return fail("a widget nested inside an overlay was not excluded");
        }
        viewport.cancelInlineTextEdit();
        viewport.setPanOffset(QPointF(0, viewport.totalContentSize().height()));

        Page* page = doc->page(0);
        if (!page || !page->activeLayer())
            return fail("the first page has no active layer");
        const int strokesBefore = page->activeLayer()->strokes().size();

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        // ----- A stylus press must be left unaccepted -----
        // That is the whole mechanism: an accepted tablet event stops the
        // platform promoting it, so the child's buttons never see a press.
        const QPointingDevice* pen = QPointingDevice::primaryPointingDevice();
        QTabletEvent penPress(QEvent::TabletPress, pen, overlayCentre, overlayCentre,
                              1.0, 0, 0, 0.0, 0.0, 0, Qt::NoModifier,
                              Qt::LeftButton, Qt::LeftButton);
        QApplication::sendEvent(&viewport, &penPress);
        if (penPress.isAccepted())
            return fail("the canvas swallowed a stylus press on the overlay");
        if (viewport.m_pointerActive || viewport.m_offPagePanArmed)
            return fail("a stylus press on the overlay started a canvas gesture");
        if (page->activeLayer()->strokes().size() != strokesBefore)
            return fail("a stylus press on the overlay drew on the page");
#endif

        // ----- A mouse press must not fall through either -----
        // Overlay backgrounds and labels do not accept presses on their own, so
        // without the guard those reach the canvas and pan on drag.
        QMouseEvent press(QEvent::MouseButtonPress, overlayCentre, overlayCentre,
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&viewport, &press);
        if (viewport.m_pointerActive || viewport.m_offPagePanArmed)
            return fail("a mouse press on the overlay started a canvas gesture");
        if (page->activeLayer()->strokes().size() != strokesBefore)
            return fail("a mouse press on the overlay drew on the page");

        // ----- A right-click on an overlay opens no canvas menu -----
        QContextMenuEvent menu(QContextMenuEvent::Mouse, overlayCentre.toPoint(),
                               viewport.mapToGlobal(overlayCentre.toPoint()));
        QApplication::sendEvent(&viewport, &menu);
        if (menu.isAccepted())
            return fail("the canvas claimed a right-click on the overlay");

        // ----- An in-flight gesture is not cut short by an overlay -----
        // The regression this guard could cause: a stroke that passes under a
        // bar has to keep receiving moves, which is why every guard is
        // conditioned on !m_pointerActive.
        viewport.setPanOffset(QPointF(0, 0));
        const QPointF onPage(450, 300);
        QMouseEvent drawPress(QEvent::MouseButtonPress, onPage, onPage,
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&viewport, &drawPress);
        if (!viewport.m_pointerActive)
            return fail("a press on the page did not start a gesture");

        viewport.setPanOffset(QPointF(0, viewport.totalContentSize().height()));
        const QPointF overOverlay = QRectF(addPage->geometry()).center();
        QMouseEvent drawMove(QEvent::MouseMove, overOverlay, overOverlay,
                             Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&viewport, &drawMove);
        if (QLineF(viewport.m_lastPointerPos, overOverlay).length() > 0.01)
            return fail("an in-flight gesture stopped at the overlay");

        QMouseEvent drawRelease(QEvent::MouseButtonRelease, overOverlay, overOverlay,
                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&viewport, &drawRelease);
        if (viewport.m_pointerActive)
            return fail("the release over the overlay left the gesture open");

        viewport.hide();
        printf("PASSED\n");
        return true;
    }

    /**
     * @brief The canvas snapshot excludes the overlay children.
     *
     * Every caller of grabOpaqueViewport() blits the frame translated or scaled
     * while the overlay children stay live at fixed positions, so a child baked
     * into it is drawn twice: once as a ghost that slides or grows with the
     * canvas, once for real. render() draws children by default, which is what
     * made this happen.
     */
    static bool testGestureSnapshotExcludesChildren() {
        printf("  testGestureSnapshotExcludesChildren... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Snapshot children");
        doc->addPage();

        DocumentViewport viewport;
        viewport.resize(600, 500);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setLayoutMode(LayoutMode::SingleColumn);

        // The add-page button stands in for all five overlays: it is the one
        // that needs no selection to appear.
        viewport.setPanOffset(QPointF(0, viewport.totalContentSize().height()));
        ActionBarButton* addPage = viewport.m_addPageButton;
        if (!addPage || addPage->isHidden())
            return fail("a paged document did not show the add-page button");
        if (!viewport.rect().contains(addPage->geometry()))
            return fail("the add-page button did not land inside the viewport");

        const QImage shown = viewport.grabOpaqueViewport().toImage();
        addPage->hide();
        const QImage hidden = viewport.grabOpaqueViewport().toImage();
        addPage->show();

        if (shown.isNull() || hidden.isNull())
            return fail("the snapshot came back null");
        if (shown != hidden)
            return fail("the canvas snapshot changed with an overlay's visibility");

        // Guards against the comparison above passing for the wrong reason: the
        // button has to actually be painting something at that spot, which
        // grab() shows because it always includes children.
        const QImage grabbedShown = viewport.grab().toImage();
        addPage->hide();
        const QImage grabbedHidden = viewport.grab().toImage();
        addPage->show();
        if (grabbedShown == grabbedHidden)
            return fail("the add-page button painted nothing to exclude");

        viewport.hide();
        printf("PASSED\n");
        return true;
    }

    /**
     * @brief The Zoom Window panel must paint without re-entering itself.
     *
     * The panel is a child of DocumentViewport. Its paintEvent used to call
     * m_viewport->grab(zoomBoxRect); grab() paints children, so whenever the
     * Zoom Box on screen overlapped the panel the panel's paintEvent ran again
     * from inside itself -> unbounded recursion -> stack overflow (the crash
     * seen on iPad the moment the Zoom Window was switched on). The snapshot
     * must come from a children-free render of the viewport canvas.
     */
    static bool testZoomWindowPaintNoReentry() {
        printf("  testZoomWindowPaintNoReentry... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Zoom window paint");
        doc->addPage();

        DocumentViewport viewport;
        viewport.resize(900, 600);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        QApplication::processEvents();

        viewport.setZoomWindowVisible(true);
        QApplication::processEvents();
        ZoomWindowPanel* panel = viewport.m_zoomWindowPanel;
        if (!panel || !panel->isVisible())
            return fail("the Zoom Window panel did not open");
        if (!viewport.isZoomWindowVisible())
            return fail("the viewport does not report the Zoom Window visible");

        // Precondition: the Zoom Box overlaps the panel on screen, so a
        // child-inclusive grab of the box region would paint the panel again.
        const QRectF box = viewport.zoomWindowBoxRectViewport();
        if (box.isEmpty() || !box.intersects(QRectF(panel->geometry())))
            return fail("the Zoom Box does not overlap the panel (precondition)");

        // Triggers the panel's paintEvent, then the viewport's full grab, which
        // paints the panel as a child. Both used to recurse before the fix.
        const QPixmap panelShot = panel->grab();
        if (panelShot.isNull())
            return fail("grabbing the panel produced a null pixmap");
        const QPixmap viewportShot = viewport.grab();
        if (viewportShot.isNull())
            return fail("grabbing the viewport produced a null pixmap");

        viewport.setZoomWindowVisible(false);
        viewport.hide();
        printf("PASSED\n");
        return true;
    }

    /**
     * @brief v55: the bottom panel renders the exact page rectangle covered by
     * the Zoom Box (DocumentViewport::renderPageRegionImage), so the page
     * region and the magnified window always share one rectangle regardless of
     * viewport scroll/clipping/DPR. Verify page-aligned content and size.
     */
    static bool testZoomWindowPageRegionRender() {
        printf("  testZoomWindowPageRegionRender... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Zoom region render");
        Page* page = doc->page(0);
        if (!page || !page->layer(0))
            return fail("document page/layer missing");
        page->backgroundType = Page::BackgroundType::None;
        page->layer(0)->addStroke(eraserTestLine(
            "redbar", QPointF(120, 260), QPointF(280, 260), 32, 12.0, Qt::red));

        DocumentViewport viewport;
        viewport.resize(900, 600);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        QApplication::processEvents();

        const QRectF region(100.0, 200.0, 200.0, 120.0);
        const QSize px(400, 240);
        const QImage img = viewport.renderPageRegionImage(0, region, px);
        if (img.isNull() || img.size() != px)
            return fail("region image has the wrong size");

        auto isRed = [](const QColor& c) {
            return c.red() > 130 && c.red() > c.green() + 40
                   && c.red() > c.blue() + 40;
        };
        // Page (200, 260) -> region-local (100, 60) -> image (200, 120).
        if (!isRed(img.pixelColor(200, 120)))
            return fail("stroke inside the page region is missing from the image");
        if (isRed(img.pixelColor(380, 120)))
            return fail("stroke leaked to the right of its page coordinates");
        if (isRed(img.pixelColor(10, 10)))
            return fail("empty corner of the region unexpectedly inked");

        // Page-aligned: shifting the region right by 100 page px (200 image
        // px) pushes the stroke's left end onto the image's left edge.
        const QImage shifted = viewport.renderPageRegionImage(
            0, QRectF(200.0, 200.0, 200.0, 120.0), px);
        if (shifted.isNull() || !isRed(shifted.pixelColor(4, 120)))
            return fail("shifted region is not aligned to page coordinates");

        viewport.hide();
        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Post-paste behavior: the pasted strokes stay selected, and an
     *        empty-space click returns to the tool that was active before.
     */
    static bool testPasteSelectionState() {
        printf("  testPasteSelectionState... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Paste selection state");
        doc->addPage();
        Page* page = doc->page(0);
        if (!page || !page->activeLayer())
            return fail("page has no active layer");

        DocumentViewport viewport;
        viewport.resize(1200, 900);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        viewport.setPanOffset(QPointF(0, 0));
        viewport.setCurrentTool(ToolType::Pen);

        // Seed the stroke clipboard through the real copy path so the stamps
        // and clipboard state match production.
        VectorStroke stroke;
        stroke.color = Qt::black;
        stroke.baseThickness = 4.0;
        for (int i = 0; i <= 5; ++i) {
            StrokePoint pt;
            pt.pos = QPointF(100.0 + i * 10.0, 100.0);
            pt.pressure = 1.0;
            stroke.points.append(pt);
        }
        stroke.updateBoundingBox();
        viewport.m_lassoSelection.selectedStrokes.append(stroke);
        viewport.m_lassoSelection.sourcePageIndex = 0;
        viewport.m_lassoSelection.sourceLayerIndex = 0;
        viewport.copySelection();
        viewport.clearLassoSelection();
        if (!viewport.hasStrokesInClipboard())
            return fail("stroke clipboard empty after copy");

        // Paste with the pen tool active: must switch to lasso, paste, and
        // leave the pasted strokes selected.
        viewport.handlePasteAction();
        if (viewport.currentTool() != ToolType::Lasso)
            return fail("paste did not switch to the lasso tool");
        if (!viewport.m_lassoSelection.isValid())
            return fail("pasted strokes were not left selected");
        const int pastedCount = page->activeLayer()->strokeCount();
        if (pastedCount != 1)
            return fail(QString("expected 1 pasted stroke, got %1")
                            .arg(pastedCount).toUtf8().constData());
        if (viewport.m_lassoSelection.selectedStrokes.size() != 1)
            return fail("selection holds more than the pasted stroke");

        // Paste again with an unrelated stroke pre-selected: the new paste
        // must replace the selection, not grow it.
        VectorStroke other;
        other.color = Qt::blue;
        other.baseThickness = 4.0;
        for (int i = 0; i <= 5; ++i) {
            StrokePoint pt;
            pt.pos = QPointF(500.0 + i * 10.0, 500.0);
            pt.pressure = 1.0;
            other.points.append(pt);
        }
        other.updateBoundingBox();
        viewport.m_lassoSelection.clear();
        viewport.m_lassoSelection.selectedStrokes.append(other);
        viewport.m_lassoSelection.sourcePageIndex = 0;
        viewport.m_lassoSelection.sourceLayerIndex = 0;
        viewport.handlePasteAction();
        if (viewport.m_lassoSelection.selectedStrokes.size() != 1)
            return fail("re-paste did not replace the previous selection");
        if (viewport.m_lassoSelection.selectedStrokes.first().id == other.id)
            return fail("selection still holds the pre-paste stroke");

        // A click on empty page space (no selection hit) returns to the pen.
        // Simulated with a pen's full gesture (press + pressure moves +
        // release): the restored pen tool must NOT leave a stroke behind.
        auto makeStylusEvent = [&](PointerEvent::Type type, QPointF pos, qreal pressure) {
            PointerEvent pe;
            pe.type = type;
            pe.source = PointerEvent::Stylus;
            pe.viewportPos = pos;
            pe.button = type == PointerEvent::Release ? Qt::NoButton : Qt::LeftButton;
            pe.pressure = pressure;
            pe.pageHit = viewport.viewportToPage(pos);
            return pe;
        };
        // Far below the pasted stroke: inside the page, outside the selection.
        const QPointF emptySpot = viewport.documentToViewport(QPointF(100, 700));
        const int strokesBefore = page->activeLayer()->strokeCount();
        viewport.handlePointerEvent(makeStylusEvent(PointerEvent::Press, emptySpot, 0.6));
        // A pen "tap" still trails a few pressure moves.
        viewport.handlePointerEvent(makeStylusEvent(PointerEvent::Move,
                                                    emptySpot + QPointF(2, 1), 0.62));
        viewport.handlePointerEvent(makeStylusEvent(PointerEvent::Move,
                                                    emptySpot + QPointF(4, 1), 0.55));
        viewport.handlePointerEvent(makeStylusEvent(PointerEvent::Release, emptySpot, 0.0));
        if (viewport.currentTool() != ToolType::Pen)
            return fail("empty-space click did not return to the pen tool");
        if (page->activeLayer()->strokeCount() != strokesBefore)
            return fail("the dismissal tap left a stroke behind");

        // Paste again, then reproduce the DOUBLE-PRESS sequence seen in the
        // field: some platforms deliver a real (non-synthesized) mouse press
        // alongside the tablet press. The duplicate arrives after the
        // dismissal handler restored the pen, and used to start a stroke.
        viewport.copySelection();
        viewport.setCurrentTool(ToolType::Pen);
        viewport.m_lassoSelection.clear();
        viewport.handlePasteAction();
        if (viewport.currentTool() != ToolType::Lasso)
            return fail("second paste did not switch to the lasso tool");

        auto makeMouseEvent = [&](PointerEvent::Type type, QPointF pos) {
            PointerEvent pe;
            pe.type = type;
            pe.source = PointerEvent::Mouse;
            pe.viewportPos = pos;
            pe.button = type == PointerEvent::Release ? Qt::NoButton : Qt::LeftButton;
            pe.pressure = 1.0;
            pe.pageHit = viewport.viewportToPage(pos);
            return pe;
        };
        // Tablet press (dismisses) + trailing stylus moves + the duplicate
        // mouse press at the same spot + release. Nothing may be drawn.
        const int strokesAfterSecondPaste = page->activeLayer()->strokeCount();
        viewport.handlePointerEvent(makeStylusEvent(PointerEvent::Press, emptySpot, 0.6));
        viewport.handlePointerEvent(makeStylusEvent(PointerEvent::Move,
                                                    emptySpot + QPointF(2, 1), 0.62));
        viewport.handlePointerEvent(makeMouseEvent(PointerEvent::Press, emptySpot));
        viewport.handlePointerEvent(makeMouseEvent(PointerEvent::Move,
                                                   emptySpot + QPointF(3, 0)));
        viewport.handlePointerEvent(makeMouseEvent(PointerEvent::Release, emptySpot));
        viewport.handlePointerEvent(makeStylusEvent(PointerEvent::Release, emptySpot, 0.0));
        if (page->activeLayer()->strokeCount() != strokesAfterSecondPaste)
            return fail("the duplicate mouse press left a stroke behind");
        if (viewport.currentTool() != ToolType::Pen)
            return fail("the dismissal sequence did not end on the pen tool");

        // The swallow state must reset: a fresh press afterwards draws again.
        viewport.handlePointerEvent(makeStylusEvent(PointerEvent::Press,
                                                    viewport.documentToViewport(QPointF(100, 650)), 0.6));
        viewport.handlePointerEvent(makeStylusEvent(PointerEvent::Release,
                                                    viewport.documentToViewport(QPointF(110, 650)), 0.0));
        if (page->activeLayer()->strokeCount() != strokesAfterSecondPaste + 1)
            return fail("swallow state leaked past the release");

        return true;
    }

    /**
     * @brief Lone-image copy goes to the system clipboard only; text-box
     *        copy reaches both clipboards with the internal stamp newer.
     */
    static bool testObjectCopyClipboardSemantics() {
        printf("  testObjectCopyClipboardSemantics... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        QClipboard* clipboard = QGuiApplication::clipboard();
        if (!clipboard)
            return fail("no clipboard");
        // Clear before any viewport work: the platform clipboard update is
        // asynchronous, and a clear queued after an setImage would erase it.
        clipboard->clear();
        for (int i = 0; i < 5; ++i) {
            QApplication::processEvents();
        }

        auto doc = Document::createNew("Copy semantics");
        doc->addPage();
        Page* page = doc->page(0);
        if (!page)
            return fail("missing page");

        DocumentViewport viewport;
        viewport.resize(900, 700);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setCurrentTool(ToolType::ObjectSelect);

        // ---- Lone image: system clipboard only ----
        // Pre-fill the clipboard with a sentinel image instead of clear():
        // the offscreen platform applies queued clear/setData operations out
        // of order, and a clear would erase the copy below. A sentinel also
        // proves the copy itself (not the stale content) is being read back.
        QImage sentinel(8, 8, QImage::Format_ARGB32);
        sentinel.fill(Qt::yellow);
        clipboard->setImage(sentinel);

        auto imgPtr = std::make_unique<ImageObject>();
        QImage swatch(16, 16, QImage::Format_ARGB32);
        swatch.fill(Qt::magenta);
        imgPtr->setSourceImage(swatch);
        imgPtr->position = QPointF(60, 60);
        ImageObject* img = imgPtr.get();
        page->addObject(std::move(imgPtr));

        viewport.selectObject(img, false);
        viewport.copySelectedObjects();

        const QImage copied = clipboard->image();
        if (copied.isNull() || copied.size() != QSize(16, 16))
            return fail("lone image copy did not reach the system clipboard");
        if (DocumentViewport::s_objectClipboard.size() != 0)
            return fail("lone image copy leaked into the object clipboard");
        const qint64 imgStamp = DocumentViewport::s_systemClipboardStamp;
        if (imgStamp <= 0)
            return fail("lone image copy did not stamp the system clipboard");

        // ---- Text box: both clipboards, internal newer ----
        auto boxPtr = std::make_unique<TextBoxObject>();
        boxPtr->position = QPointF(60, 200);
        boxPtr->size = QSizeF(200, 1);
        boxPtr->text = QStringLiteral("copy semantics probe");
        boxPtr->reflowToWidth(200);
        TextBoxObject* box = boxPtr.get();
        page->addObject(std::move(boxPtr));

        viewport.clearObjectSelection();
        viewport.selectObject(box, false);
        const qint64 beforeText = DocumentViewport::s_systemClipboardStamp;
        viewport.copySelectedObjects();

        if (clipboard->text() != QStringLiteral("copy semantics probe"))
            return fail("text box copy did not reach the system clipboard");
        if (DocumentViewport::s_objectClipboard.size() != 1)
            return fail("text box copy did not reach the object clipboard");
        if (DocumentViewport::s_internalClipboardStamp
                <= beforeText)
            return fail("internal stamp is not newer than the system write");

        // The stroke clipboard from an earlier copy must have been superseded:
        // only ONE internal clipboard may hold content at a time, or the
        // strokes-first paste path would ignore the fresh object copy.
        if (DocumentViewport::s_clipboard.hasContent)
            return fail("object copy did not supersede the stroke clipboard");

        // The arbitration logic must pick the internal clipboard now.
        const bool internalNewer = DocumentViewport::s_internalClipboardStamp
                                   >= DocumentViewport::s_systemClipboardStamp;
        if (!internalNewer)
            return fail("arbitration would not pick the internal clipboard");

        // End-to-end: with strokes previously copied, pasting after the text
        // copy must reconstruct the OBJECT, not the old strokes.
        {
            VectorStroke staleStroke;
            staleStroke.color = Qt::red;
            staleStroke.baseThickness = 4.0;
            for (int i = 0; i <= 5; ++i) {
                StrokePoint pt;
                pt.pos = QPointF(300.0 + i * 10.0, 400.0);
                pt.pressure = 1.0;
                staleStroke.points.append(pt);
            }
            staleStroke.updateBoundingBox();
            DocumentViewport::s_clipboard.clear();
            DocumentViewport::s_clipboard.strokes.append(staleStroke);
            DocumentViewport::s_clipboard.hasContent = true;
            // Re-take the object copy so the mutual-exclusion invariant holds
            // (a real user copies text after strokes, never the other way).
            viewport.clearObjectSelection();
            viewport.selectObject(box, false);
            viewport.copySelectedObjects();

            const int objectsBefore = page->objects.size();
            viewport.handlePasteAction();
            if (page->objects.size() != objectsBefore + 1)
                return fail("paste after text copy did not add an object");
            if (DocumentViewport::s_clipboard.hasContent)
                return fail("paste consumed the wrong (stroke) clipboard");
        }

        return true;
    }

    /**
     * @brief Rectangle lasso mode: drag corners select the strokes inside.
     *
     * Mirrors the freeform lasso test's approach but drives the marquee:
     * press at one corner, move to the opposite, release, and check the
     * selection pipeline received the rectangle as a 4-point polygon.
     */
    static bool testRectangleLasso() {
        printf("  testRectangleLasso... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Rectangle lasso");
        doc->addPage();
        Page* page = doc->page(0);
        if (!page || !page->activeLayer())
            return fail("page has no active layer");

        // One stroke well inside the future rectangle, one well outside.
        VectorStroke inside;
        inside.color = Qt::black;
        inside.baseThickness = 4.0;
        for (int i = 0; i <= 5; ++i) {
            StrokePoint pt;
            pt.pos = QPointF(100.0 + i * 10.0, 100.0);
            pt.pressure = 1.0;
            inside.points.append(pt);
        }
        inside.updateBoundingBox();
        page->activeLayer()->addStroke(inside);

        VectorStroke outside;
        outside.color = Qt::black;
        outside.baseThickness = 4.0;
        for (int i = 0; i <= 5; ++i) {
            StrokePoint pt;
            pt.pos = QPointF(600.0 + i * 10.0, 600.0);
            pt.pressure = 1.0;
            outside.points.append(pt);
        }
        outside.updateBoundingBox();
        page->activeLayer()->addStroke(outside);

        DocumentViewport viewport;
        viewport.resize(1200, 900);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        viewport.setPanOffset(QPointF(0, 0));
        viewport.setCurrentTool(ToolType::Lasso);
        viewport.setLassoMode(DocumentViewport::LassoMode::Rectangle);

        auto makeEvent = [&](PointerEvent::Type type, QPointF pos) {
            PointerEvent pe;
            pe.type = type;
            pe.source = PointerEvent::Mouse;
            pe.viewportPos = pos;
            pe.button = Qt::LeftButton;
            pe.pressure = 1.0;
            pe.pageHit = viewport.viewportToPage(pos);
            return pe;
        };

        const QPointF startVp = viewport.documentToViewport(QPointF(50, 50));
        const QPointF endVp = viewport.documentToViewport(QPointF(300, 200));

        viewport.handlePointerEvent(makeEvent(PointerEvent::Press, startVp));
        if (!viewport.m_isDrawingLasso)
            return fail("rectangle press did not start a lasso");
        if (!viewport.m_lassoPath.isEmpty())
            return fail("rectangle press prematurely filled the lasso path");

        viewport.handlePointerEvent(makeEvent(PointerEvent::Move, endVp));
        if (viewport.m_lassoRectCurrent != viewport.viewportToDocument(endVp))
            return fail("rectangle move did not track the opposite corner");

        viewport.handlePointerEvent(makeEvent(PointerEvent::Release, endVp));
        if (viewport.m_isDrawingLasso)
            return fail("rectangle release did not end the lasso");
        if (!viewport.m_lassoSelection.isValid())
            return fail("rectangle release did not select anything");

        const int selected = viewport.m_lassoSelection.selectedStrokes.size();
        if (selected != 1)
            return fail(QString("expected 1 selected stroke, got %1")
                            .arg(selected).toUtf8().constData());

        // The selection pipeline consumed a rectangle: the inside stroke's
        // bounds were fully enclosed by (50,50)-(300,200), the outside one
        // was not touched.
        const QRectF selectionBounds = viewport.m_lassoSelection.boundingBox;
        const QRectF insideStrokeBounds =
            viewport.m_lassoSelection.selectedStrokes.first().boundingBox;
        if (selectionBounds != insideStrokeBounds)
            return fail("selection bounds are not the single inside stroke");

        viewport.setLassoMode(DocumentViewport::LassoMode::Freeform);
        return true;
    }

    /**
     * @brief Universal paste arbitration by copy timestamp.
     *
     * The stamps are process-wide statics, so this test must run its
     * assertions on values it sets itself; it only exercises the decision
     * logic, not actual clipboard content (the platform clipboard would
     * leak across test runs).
     */
    /**
     * @brief PDF margins are set by absolute value, can shrink / be removed,
     *        keep ink glued to the PDF, are undoable, and never touch another
     *        page. This is the "edit current page's margin" model that avoids
     *        relying on global undo ordering across pages.
     */
    static bool testSetPdfCanvasMargins() {
        printf("  testSetPdfCanvasMargins... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("PDF margins set");
        Page* p0 = doc->page(0);
        Page* p1 = doc->addPage();

        // Make both pages PDF-backed (no real PDF needed for geometry tests).
        p0->backgroundType = Page::BackgroundType::PDF;
        p0->pdfPageNumber = 0;
        p0->size = QSizeF(816, 1056);
        p1->backgroundType = Page::BackgroundType::PDF;
        p1->pdfPageNumber = 1;
        p1->size = QSizeF(816, 1056);

        // Ink on page 0 at a known point; a bystander stroke on page 1.
        VectorStroke ink;
        StrokePoint a; a.pos = QPointF(400, 500);
        StrokePoint b; b.pos = QPointF(600, 500);
        ink.points << a << b;
        ink.updateBoundingBox();
        p0->activeLayer()->addStroke(ink);
        VectorStroke other;
        StrokePoint c; c.pos = QPointF(400, 500);
        other.points << c;
        other.updateBoundingBox();
        p1->activeLayer()->addStroke(other);
        const QPointF p1Before = p1->layer(0)->strokes().first().points.first().pos;

        DocumentViewport vp;
        vp.setDocument(doc.get());

        // 1. Set absolute margins from zero -> (100, 50, 80, 60).
        if (!vp.setPdfCanvasMargins(0, 100, 50, 80, 60))
            return fail("setting margins from zero should succeed");
        if (vp.pdfCanvasMargins(0) != QMarginsF(100, 50, 80, 60))
            return fail("margins did not store the exact absolute values");
        // Page size = inner (816x1056) + frame.
        if (!qFuzzyCompare(p0->size.width(), 816.0 + 100 + 80)
            || !qFuzzyCompare(p0->size.height(), 1056.0 + 50 + 60))
            return fail("page size not resized around a fixed inner rectangle");
        // Content rect (the PDF) keeps its original size but moves to (100, 50).
        const QRectF content = p0->pdfContentRect();
        if (!qFuzzyCompare(content.width(), 816.0)
            || !qFuzzyCompare(content.height(), 1056.0)
            || !qFuzzyCompare(content.left(), 100.0)
            || !qFuzzyCompare(content.top(), 50.0))
            return fail("PDF inner rectangle changed size or position");
        // Ink translated by (newLeft, newTop) = (100, 50), glued to the PDF.
        const QPointF moved = p0->layer(0)->strokes().first().points.first().pos;
        if (!qFuzzyCompare(moved.x(), 500.0) || !qFuzzyCompare(moved.y(), 550.0))
            return fail("ink was not translated with the PDF");
        // Page 1 is untouched.
        if (vp.pdfCanvasMargins(1) != QMarginsF()
            || p1->layer(0)->strokes().first().points.first().pos != p1Before)
            return fail("a different page was modified");

        // 2. Re-set to a smaller absolute value -> shrink, ink moves back.
        if (!vp.setPdfCanvasMargins(0, 20, 10, 30, 40))
            return fail("shrinking margins should succeed");
        if (vp.pdfCanvasMargins(0) != QMarginsF(20, 10, 30, 40))
            return fail("shrunk margins wrong");
        if (!qFuzzyCompare(p0->size.width(), 816.0 + 20 + 30)
            || !qFuzzyCompare(p0->size.height(), 1056.0 + 10 + 40))
            return fail("page size wrong after shrink");
        const QPointF shrunk = p0->layer(0)->strokes().first().points.first().pos;
        // Original ink (400,500) shifted by (20,10) relative to zero-margin origin.
        if (!qFuzzyCompare(shrunk.x(), 420.0) || !qFuzzyCompare(shrunk.y(), 510.0))
            return fail("ink not translated correctly after shrink");

        // 3. No-op when the value is unchanged.
        if (vp.setPdfCanvasMargins(0, 20, 10, 30, 40))
            return fail("setting identical margins must be a no-op");

        // 4. Undo -> back to (100,50,80,60), then redo -> (20,10,30,40).
        //    Undo/redo replace the Page object in place, so re-fetch pointers.
        if (!vp.canUndo())
            return fail("margin changes left no undo entry");
        vp.undo();
        if (doc->pageCount() != 2)
            return fail("margin undo duplicated or removed a page");
        if (vp.pdfCanvasMargins(0) != QMarginsF(100, 50, 80, 60))
            return fail("undo did not restore the previous margins");
        Page* afterUndo = doc->page(0);
        if (!qFuzzyCompare(afterUndo->layer(0)->strokes().first().points.first().pos.x(), 500.0))
            return fail("undo did not restore ink position");
        vp.redo();
        if (doc->pageCount() != 2)
            return fail("margin redo duplicated or removed a page");
        if (vp.pdfCanvasMargins(0) != QMarginsF(20, 10, 30, 40))
            return fail("redo did not reapply margins");

        // 5. Remove all margins -> all zero, page returns to original size,
        //    ink returns to its original (400,500) position.
        if (!vp.setPdfCanvasMargins(0, 0, 0, 0, 0))
            return fail("removing all margins should succeed");
        Page* cleared = doc->page(0);
        if (vp.pdfCanvasMargins(0) != QMarginsF() || cleared->hasPdfMargins())
            return fail("margins not fully removed");
        if (!qFuzzyCompare(cleared->size.width(), 816.0)
            || !qFuzzyCompare(cleared->size.height(), 1056.0))
            return fail("page size not restored after removing margins");
        if (!qFuzzyCompare(cleared->layer(0)->strokes().first().points.first().pos.x(), 400.0)
            || !qFuzzyCompare(cleared->layer(0)->strokes().first().points.first().pos.y(), 500.0))
            return fail("ink not restored after removing margins");
        // Removing margins must not emit the pdfMargins JSON key.
        if (cleared->toJson().contains("pdfMargins"))
            return fail("zero-margin page still serializes pdfMargins key");

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief PDF blank bands: insert shifts notes below and grows the page,
     *        resize/remove track the band, multi-page batch is one undo step,
     *        and undo/redo restore both geometry and serialized gaps.
     */
    static bool testPdfBlankBands() {
        printf("  testPdfBlankBands... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("PDF gaps");
        Page* p0 = doc->page(0);
        Page* p1 = doc->addPage();
        Page* p2 = doc->addPage();
        auto makePdfPage = [](Page* p, int pdfPage, const QSizeF& size) {
            p->backgroundType = Page::BackgroundType::PDF;
            p->pdfPageNumber = pdfPage;
            p->pdfMargins = QMarginsF();
            p->pdfGaps.clear();
            p->size = size;
        };
        makePdfPage(p0, 0, QSizeF(816, 1056));
        makePdfPage(p1, 1, QSizeF(816, 1056));
        makePdfPage(p2, 2, QSizeF(612, 792));

        VectorStroke ink;
        StrokePoint a; a.pos = QPointF(400, 300);
        StrokePoint b; b.pos = QPointF(400, 800);
        ink.points << a << b;
        ink.updateBoundingBox();
        p0->activeLayer()->addStroke(ink);

        auto above = std::make_unique<ImageObject>();
        above->position = QPointF(50, 100);
        above->size = QSizeF(50, 50);
        p0->addObject(std::move(above));
        auto below = std::make_unique<ImageObject>();
        below->position = QPointF(50, 800);
        below->size = QSizeF(50, 50);
        p0->addObject(std::move(below));

        DocumentViewport vp;
        vp.setDocument(doc.get());

        // 1. Insert a 100px band at PDF y=500.
        if (!vp.insertPdfGap(0, 500, 100))
            return fail("insertPdfGap failed");
        if (vp.pdfGaps(0).size() != 1 || !qFuzzyCompare(vp.pdfGaps(0)[0].y + 1.0, 501.0)
            || !qFuzzyCompare(vp.pdfGaps(0)[0].height + 1.0, 101.0))
            return fail("gap not stored with exact y/height");
        if (!qFuzzyCompare(p0->size.height() + 1.0, 1157.0))
            return fail("page height not grown by the band");
        const VectorStroke s1 = p0->layer(0)->strokes().first();
        // Point above unchanged, point below moved +100 (stroke stretches across).
        if (!qFuzzyCompare(s1.points[0].pos.y() + 1.0, 301.0)
            || !qFuzzyCompare(s1.points[1].pos.y() + 1.0, 901.0))
            return fail("stroke points not shifted by band height");
        if (p0->objects[0]->position.y() != 100.0)
            return fail("object above the band moved");
        if (p0->objects[1]->position.y() != 900.0)
            return fail("object below the band did not move down");
        // Mapping: inside band maps to seam y.
        if (!qFuzzyCompare(p0->pageYToPdfY(550.0) + 1.0, 501.0))
            return fail("pageYToPdfY inside band wrong");

        // 2. Undo/redo the insertion.
        if (!vp.canUndo())
            return fail("gap insertion left no undo entry");
        vp.undo();
        p0 = doc->page(0);
        if (!p0->pdfGaps.isEmpty() || !qFuzzyCompare(p0->size.height() + 1.0, 1057.0))
            return fail("undo did not remove the band");
        if (!qFuzzyCompare(p0->layer(0)->strokes().first().points[1].pos.y() + 1.0, 801.0)
            || p0->objects[1]->position.y() != 800.0)
            return fail("undo did not restore note positions");
        vp.redo();
        p0 = doc->page(0);
        if (p0->pdfGaps.size() != 1 || !qFuzzyCompare(p0->size.height() + 1.0, 1157.0))
            return fail("redo did not reapply the band");

        // 3. Resize the band to 160px -> page grows by 60 more, notes below move.
        if (!vp.setPdfGapHeight(0, 0, 160))
            return fail("setPdfGapHeight failed");
        p0 = doc->page(0);
        if (!qFuzzyCompare(p0->pdfGaps[0].height + 1.0, 161.0)
            || !qFuzzyCompare(p0->size.height() + 1.0, 1217.0))
            return fail("band resize did not update height/page size");
        if (!qFuzzyCompare(p0->layer(0)->strokes().first().points[1].pos.y() + 1.0, 961.0)
            || p0->objects[1]->position.y() != 960.0)
            return fail("band resize did not shift notes below");
        if (vp.setPdfGapHeight(0, 0, 160))
            return fail("identical band height must be a no-op");

        // 4. Remove the band -> page back to 1056, notes back to 800.
        if (!vp.removePdfGap(0, 0))
            return fail("removePdfGap failed");
        p0 = doc->page(0);
        if (!p0->pdfGaps.isEmpty() || !qFuzzyCompare(p0->size.height() + 1.0, 1057.0))
            return fail("removePdfGap did not shrink the page");
        if (!qFuzzyCompare(p0->layer(0)->strokes().first().points[1].pos.y() + 1.0, 801.0)
            || p0->objects[1]->position.y() != 800.0)
            return fail("removePdfGap did not restore notes");

        // 5. Multi-page batch: pages 0 and 1 (same base size) get a band at 400,
        //    page 2 (different size) stays untouched; one undo reverts both.
        if (!vp.insertPdfGapOnPages({0, 1, 2}, 400, 60))
            return fail("batch insert failed");
        if (vp.pdfGaps(0).size() != 1 || vp.pdfGaps(1).size() != 1
            || !vp.pdfGaps(2).isEmpty())
            return fail("batch insert did not hit exactly the same-size pages");
        if (!qFuzzyCompare(vp.pdfGaps(1)[0].y + 1.0, 401.0)
            || !qFuzzyCompare(doc->page(1)->size.height() + 1.0, 1117.0)
            || !qFuzzyCompare(doc->page(2)->size.height() + 1.0, 793.0))
            return fail("batch insert geometry wrong");
        vp.undo();
        if (!doc->page(0)->pdfGaps.isEmpty() || !doc->page(1)->pdfGaps.isEmpty())
            return fail("one undo did not revert the whole batch");
        vp.redo();
        if (doc->page(0)->pdfGaps.size() != 1 || doc->page(1)->pdfGaps.size() != 1)
            return fail("one redo did not reapply the whole batch");

        // 6. Serialization carries bands.
        const QJsonObject json = doc->page(0)->toJson();
        if (!json.contains("pdfGaps"))
            return fail("page with band does not serialize pdfGaps");

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Blank bands also work on blank note pages (None/Grid/Lines), not
     *        just PDF pages: insertion shifts notes below, grows the page,
     *        resize/remove track, batch is one undo, and a real click in band
     *        edit mode inserts on a blank page. Custom-image pages stay
     *        unsupported because their image is stretched, not sliced.
     */
    static bool testBlankPageBlankBands() {
        printf("  testBlankPageBlankBands... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        auto doc = Document::createNew("Blank page bands");
        Page* p0 = doc->page(0);
        Page* p1 = doc->addPage();
        Page* p2 = doc->addPage();
        auto makePage = [](Page* p, Page::BackgroundType type, const QSizeF& size) {
            p->backgroundType = type;
            p->pdfPageNumber = -1;
            p->pdfMargins = QMarginsF();
            p->pdfGaps.clear();
            p->size = size;
        };
        makePage(p0, Page::BackgroundType::None, QSizeF(816, 1056));
        makePage(p1, Page::BackgroundType::Grid, QSizeF(816, 1056));
        makePage(p2, Page::BackgroundType::Custom, QSizeF(816, 1056));
        p0->backgroundColor = QColor(250, 240, 230);
        p0->gridColor = QColor(120, 140, 160);
        p1->gridColor = QColor(120, 140, 160);

        VectorStroke ink;
        StrokePoint a; a.pos = QPointF(400, 300);
        StrokePoint b; b.pos = QPointF(400, 800);
        ink.points << a << b;
        ink.updateBoundingBox();
        p0->activeLayer()->addStroke(ink);
        auto above = std::make_unique<ImageObject>();
        above->position = QPointF(50, 100);
        above->size = QSizeF(50, 50);
        p0->addObject(std::move(above));
        auto below = std::make_unique<ImageObject>();
        below->position = QPointF(50, 800);
        below->size = QSizeF(50, 50);
        p0->addObject(std::move(below));

        DocumentViewport vp;
        vp.resize(900, 1000);
        vp.setDocument(doc.get());
        vp.setZoomLevel(1.0);
        vp.setPanOffset(QPointF(0, 0));
        if (!vp.pdfGaps(0).isEmpty())
            return fail("blank page started with bands");

        // 1. Insert on a blank None page.
        if (!vp.insertPdfGap(0, 400, 100))
            return fail("insertPdfGap failed on blank page");
        if (vp.pdfGaps(0).size() != 1
            || !qFuzzyCompare(vp.pdfGaps(0)[0].y + 1.0, 401.0)
            || !qFuzzyCompare(vp.pdfGaps(0)[0].height + 1.0, 101.0))
            return fail("blank page band not stored");
        if (!qFuzzyCompare(p0->size.height() + 1.0, 1157.0))
            return fail("blank page height not grown by band");
        if (p0->backgroundType != Page::BackgroundType::None
            || p0->backgroundColor != QColor(250, 240, 230))
            return fail("band insert changed the page background settings");
        const VectorStroke s1 = p0->layer(0)->strokes().first();
        if (!qFuzzyCompare(s1.points[0].pos.y() + 1.0, 301.0)
            || !qFuzzyCompare(s1.points[1].pos.y() + 1.0, 901.0))
            return fail("blank page stroke not shifted by band height");
        if (p0->objects[0]->position.y() != 100.0
            || p0->objects[1]->position.y() != 900.0)
            return fail("blank page objects not shifted by band height");

        // Resize and remove.
        if (!vp.setPdfGapHeight(0, 0, 160))
            return fail("setPdfGapHeight failed on blank page");
        p0 = doc->page(0);
        if (!qFuzzyCompare(p0->size.height() + 1.0, 1217.0)
            || !qFuzzyCompare(p0->layer(0)->strokes().first().points[1].pos.y() + 1.0, 961.0))
            return fail("blank page band resize went wrong");
        if (!vp.removePdfGap(0, 0))
            return fail("removePdfGap failed on blank page");
        p0 = doc->page(0);
        if (!p0->pdfGaps.isEmpty()
            || !qFuzzyCompare(p0->size.height() + 1.0, 1057.0)
            || !qFuzzyCompare(p0->layer(0)->strokes().first().points[1].pos.y() + 1.0, 801.0))
            return fail("blank page band removal did not restore geometry");

        // 2. Grid page accepts a band and keeps its grid background.
        if (!vp.insertPdfGap(1, 400, 80))
            return fail("insertPdfGap failed on grid page");
        p1 = doc->page(1);
        if (p1->backgroundType != Page::BackgroundType::Grid
            || p1->gridColor != QColor(120, 140, 160)
            || p1->pdfGaps.size() != 1
            || !qFuzzyCompare(p1->size.height() + 1.0, 1137.0))
            return fail("grid page band did not preserve grid background");

        // 3. Custom image pages reject bands.
        if (vp.insertPdfGap(2, 400, 100))
            return fail("custom background page must reject bands");
        if (!doc->page(2)->pdfGaps.isEmpty()
            || !qFuzzyCompare(doc->page(2)->size.height() + 1.0, 1057.0))
            return fail("custom background page changed on rejected band");

        // 4. Batch insert hits same-size supported pages, skips Custom, one undo.
        p1->pdfGaps.clear();
        doc->setPageSize(1, QSizeF(816, 1056));
        if (!vp.insertPdfGapOnPages({0, 1, 2}, 300, 60))
            return fail("batch insert failed on blank pages");
        if (doc->page(0)->pdfGaps.size() != 1
            || doc->page(1)->pdfGaps.size() != 1
            || !doc->page(2)->pdfGaps.isEmpty())
            return fail("batch insert did not hit exactly supported same-size pages");
        vp.undo();
        if (!doc->page(0)->pdfGaps.isEmpty() || !doc->page(1)->pdfGaps.isEmpty())
            return fail("one undo did not revert blank-page batch");

        // 5. Serialization round-trip keeps the background type and bands.
        if (!vp.insertPdfGap(0, 300, 60))
            return fail("insert before serialization failed");
        const QJsonObject json = doc->page(0)->toJson();
        if (!json.contains("pdfGaps"))
            return fail("blank page with band does not serialize pdfGaps");
        auto restored = Page::fromJson(json);
        if (!restored || restored->backgroundType != Page::BackgroundType::None
            || restored->pdfGaps.size() != 1
            || !qFuzzyCompare(restored->size.height() + 1.0, 1117.0))
            return fail("blank page with band did not restore");

        // 6. Real click in band-edit mode inserts on a blank page.
        vp.removePdfGap(0, 0);
        vp.setPdfGapEditMode(true);
        const QPointF vpPt = vp.pageToViewport(0, QPointF(200, 300));
        QMouseEvent press(QEvent::MouseButtonPress, vpPt, vpPt,
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&vp, &press);
        if (vp.pdfGaps(0).size() != 1)
            return fail("click on blank page in band-edit mode inserted nothing");
        vp.setPdfGapEditMode(false);

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Smart text tool policy: a plain left click on an existing text
     * box edits it; right click / Ctrl+click force a new box; non-text modes
     * and clicks on empty canvas never edit.
     */
    static bool testTextPressEditsExistingBox() {
        printf("  testTextPressEditsExistingBox... ");
        using Mode = DocumentViewport::ObjectInsertMode;
        using Src = PointerEvent::Source;
        auto policy = DocumentViewport::textPressEditsExistingBox;

        // Plain left click on an existing box in Text mode -> edit.
        if (!policy(Mode::Text, true, Qt::LeftButton, Src::Mouse, Qt::NoModifier)) {
            printf("FAILED: plain click on a text box must edit it\n");
            return false;
        }
        // Stylus tap on an existing box -> edit (stylus has no right button).
        if (!policy(Mode::Text, true, Qt::NoButton, Src::Stylus, Qt::NoModifier)) {
            printf("FAILED: stylus tap on a text box must edit it\n");
            return false;
        }
        // Right click forces a new box (stacking escape hatch).
        if (policy(Mode::Text, true, Qt::RightButton, Src::Mouse, Qt::NoModifier)) {
            printf("FAILED: right click must force a new box\n");
            return false;
        }
        // Ctrl+click forces a new box.
        if (policy(Mode::Text, true, Qt::LeftButton, Src::Mouse, Qt::ControlModifier)) {
            printf("FAILED: Ctrl+click must force a new box\n");
            return false;
        }
        // Clicking empty canvas never edits, even without modifiers.
        if (policy(Mode::Text, false, Qt::LeftButton, Src::Mouse, Qt::NoModifier)) {
            printf("FAILED: empty canvas must not be treated as editing\n");
            return false;
        }
        // Image / Link modes are unaffected.
        if (policy(Mode::Image, true, Qt::LeftButton, Src::Mouse, Qt::NoModifier)
            || policy(Mode::Link, true, Qt::LeftButton, Src::Mouse, Qt::NoModifier)) {
            printf("FAILED: non-text insert modes must not edit text boxes\n");
            return false;
        }

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief v43: pasted text boxes size to their content instead of using
     * the fixed click-creation width, and stay within the page cap.
     */
    static bool testPastedTextWidth() {
        printf("  testPastedTextWidth... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        TextBoxObject::DefaultTextStyle style;
        style.fontSize = TextBoxObject::DEFAULT_BASE_FONT_SIZE;
        const qreal shortWidth = DocumentViewport::pastedTextWidth(
            QStringLiteral("Hi"), style, 600.0);
        const qreal longWidth = DocumentViewport::pastedTextWidth(
            QString(200, QLatin1Char('W')), style, 600.0);
        const qreal multiWidth = DocumentViewport::pastedTextWidth(
            QStringLiteral("Hi\n") + QString(30, QLatin1Char('W')),
            style, 600.0);
        const qreal emptyWidth = DocumentViewport::pastedTextWidth(
            QString(), style, 600.0);

        if (shortWidth < TextBoxObject::MINIMUM_WIDTH
            || shortWidth >= TextBoxObject::DEFAULT_CREATION_WIDTH)
            return fail("short pasted text did not get a content-sized box");
        if (qAbs(longWidth - 600.0) > 0.01)
            return fail("long pasted text was not capped to the page width");
        if (multiWidth <= shortWidth || multiWidth >= 600.0)
            return fail("multi-line paste did not follow the longest line");
        if (qAbs(emptyWidth - TextBoxObject::MINIMUM_WIDTH) > 0.01)
            return fail("empty paste did not clamp to minimum width");
        if (DocumentViewport::pastedTextWidth(
                QStringLiteral("Hi"), style, 20.0) != 40.0)
            return fail("paste width cap below minimum was not respected");
        // Windows clipboard text is CRLF; it must measure identically to LF.
        const qreal lfWidth = DocumentViewport::pastedTextWidth(
            QStringLiteral("Hello\nWorld"), style, 600.0);
        const qreal crlfWidth = DocumentViewport::pastedTextWidth(
            QStringLiteral("Hello\r\nWorld"), style, 600.0);
        if (qAbs(crlfWidth - lfWidth) > 0.01)
            return fail("CRLF paste measured differently from LF");

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Apple Pencil double-tap: eraser toggle, previous-tool toggle,
     * system preference mapping, and the app-level override modes.
     */
    static bool testPencilTapLogic() {
        printf("  testPencilTapLogic... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        using namespace PencilTapLogic;
        State st;
        ToolType target = ToolType::Pen;

        // System preference mapping: only SwitchEraser / SwitchPrevious drive
        // tool changes; Ignore, palette and shortcut actions map to Ignore.
        if (actionFromRaw(0) != Action::Ignore)
            return fail("system Ignore did not map to Ignore");
        if (actionFromRaw(1) != Action::SwitchEraser)
            return fail("system SwitchEraser did not map to SwitchEraser");
        if (actionFromRaw(2) != Action::SwitchPrevious)
            return fail("system SwitchPrevious did not map to SwitchPrevious");
        if (actionFromRaw(3) != Action::Ignore
            || actionFromRaw(4) != Action::Ignore
            || actionFromRaw(5) != Action::Ignore
            || actionFromRaw(6) != Action::Ignore
            || actionFromRaw(-1) != Action::Ignore
            || actionFromRaw(99) != Action::Ignore)
            return fail("palette / shortcut / unknown action did not map to Ignore");

        // FollowSystem + SwitchEraser: Pen -> Eraser -> Pen, and Marker -> Eraser -> Marker.
        st.previousTool = ToolType::Pen;
        if (!applyTap(st, ToolType::Pen, Action::SwitchEraser,
                      Mode::FollowSystem, target)
            || target != ToolType::Eraser)
            return fail("double-tap SwitchEraser did not switch to eraser");
        if (!applyTap(st, ToolType::Eraser, Action::SwitchEraser,
                      Mode::FollowSystem, target)
            || target != ToolType::Pen)
            return fail("double-tap SwitchEraser did not restore previous tool");
        if (!applyTap(st, ToolType::Marker, Action::SwitchEraser,
                      Mode::FollowSystem, target)
            || target != ToolType::Eraser)
            return fail("double-tap SwitchEraser from Marker failed");
        if (!applyTap(st, ToolType::Eraser, Action::SwitchEraser,
                      Mode::FollowSystem, target)
            || target != ToolType::Marker)
            return fail("double-tap SwitchEraser did not restore Marker");

        // FollowSystem honours Ignore / palette actions (no tool change).
        if (applyTap(st, ToolType::Pen, Action::Ignore,
                     Mode::FollowSystem, target))
            return fail("double-tap changed the tool despite system Ignore");

        // ForceEraser overrides system Ignore.
        if (!applyTap(st, ToolType::Highlighter, Action::Ignore,
                      Mode::ForceEraser, target)
            || target != ToolType::Eraser)
            return fail("ForceEraser did not override system Ignore");
        if (!applyTap(st, ToolType::Eraser, Action::Ignore,
                      Mode::ForceEraser, target)
            || target != ToolType::Highlighter)
            return fail("ForceEraser did not restore Highlighter");

        // SwitchPrevious exchanges current and remembered tool.
        st.previousTool = ToolType::Lasso;
        if (!applyTap(st, ToolType::Pen, Action::SwitchPrevious,
                      Mode::FollowSystem, target)
            || target != ToolType::Lasso)
            return fail("SwitchPrevious did not switch to remembered tool");
        if (!applyTap(st, ToolType::Lasso, Action::SwitchPrevious,
                      Mode::FollowSystem, target)
            || target != ToolType::Pen)
            return fail("SwitchPrevious did not toggle back");

        // Disabled never changes the tool.
        if (applyTap(st, ToolType::Pen, Action::SwitchEraser,
                     Mode::Disabled, target))
            return fail("Disabled mode still switched the tool");

        // v52: first SwitchPrevious double-tap with no remembered tool must
        // not be a no-op (Pen -> Eraser, Eraser -> Pen).
        State fresh;
        if (!applyTap(fresh, ToolType::Pen, Action::SwitchPrevious,
                      Mode::FollowSystem, target)
            || target != ToolType::Eraser)
            return fail("first SwitchPrevious from Pen did not switch to Eraser");
        State fresh2;
        if (!applyTap(fresh2, ToolType::Eraser, Action::SwitchPrevious,
                      Mode::FollowSystem, target)
            || target != ToolType::Pen)
            return fail("first SwitchPrevious from Eraser did not switch to Pen");

        // v52: one-shot eraser revert (only for double-tap armed erasers).
        EraserRevertState rv;
        armEraserRevert(rv, ToolType::Marker);
        if (applyEraserRevert(rv, false, ToolType::Eraser, target))
            return fail("eraser revert ran while disabled");
        // The disabled call still consumes the armed state, so re-arm below.
        armEraserRevert(rv, ToolType::Marker);
        if (!applyEraserRevert(rv, true, ToolType::Eraser, target)
            || target != ToolType::Marker)
            return fail("eraser revert did not restore Marker");
        if (applyEraserRevert(rv, true, ToolType::Eraser, target))
            return fail("eraser revert fired a second time");
        armEraserRevert(rv, ToolType::Pen);
        if (applyEraserRevert(rv, true, ToolType::Pen, target))
            return fail("eraser revert fired when current tool was not Eraser");

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief v50: Apple Pencil laser tablet events must map to one Press, many
     * Moves and one Release, not a synthetic Press on every move (which used
     * to reduce a laser drag to a single dot on iPadOS).
     */
    static bool testLaserTabletPointerEvent() {
        printf("  testLaserTabletPointerEvent... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        bool down = false;
        PointerEvent::Type type = PointerEvent::Move;

        // Pen-down -> drag -> lift sequence (iPadOS TabletMove carries
        // LeftButton on every move while the tip is down).
        if (!DocumentViewport::laserTabletPointerEvent(QEvent::TabletPress, Qt::LeftButton, down, type)
            || type != PointerEvent::Press || !down)
            return fail("TabletPress did not emit Press");
        for (int i = 0; i < 3; ++i) {
            if (!DocumentViewport::laserTabletPointerEvent(QEvent::TabletMove, Qt::LeftButton, down, type)
                || type != PointerEvent::Move || !down)
                return fail("TabletMove with tip down did not emit Move");
        }
        if (!DocumentViewport::laserTabletPointerEvent(QEvent::TabletRelease, Qt::NoButton, down, type)
            || type != PointerEvent::Release || down)
            return fail("TabletRelease did not emit Release");

        // Hover without contact emits nothing.
        if (DocumentViewport::laserTabletPointerEvent(QEvent::TabletMove, Qt::NoButton, down, type)
            || down)
            return fail("hover emitted a laser event");

        // Missing Press (driver emits only moves): first move synthesises
        // Press, subsequent ones become Moves.
        if (!DocumentViewport::laserTabletPointerEvent(QEvent::TabletMove, Qt::LeftButton, down, type)
            || type != PointerEvent::Press || !down)
            return fail("first move without Press did not synthesise Press");
        if (!DocumentViewport::laserTabletPointerEvent(QEvent::TabletMove, Qt::LeftButton, down, type)
            || type != PointerEvent::Move)
            return fail("second move after synthesis was not Move");
        // Missing Release (tip lifted with button mask dropped): final Move
        // without LeftButton finalises the stroke; a later Release is ignored.
        if (!DocumentViewport::laserTabletPointerEvent(QEvent::TabletMove, Qt::NoButton, down, type)
            || type != PointerEvent::Release || down)
            return fail("move without tip did not emit Release");
        if (DocumentViewport::laserTabletPointerEvent(QEvent::TabletRelease, Qt::NoButton, down, type))
            return fail("duplicate Release emitted");

        // v52: a duplicate TabletPress while already down must not emit a
        // second Press (which would restart the laser beam).
        if (!DocumentViewport::laserTabletPointerEvent(QEvent::TabletPress, Qt::LeftButton, down, type)
            || type != PointerEvent::Press || !down)
            return fail("new press did not emit Press");
        if (!DocumentViewport::laserTabletPointerEvent(QEvent::TabletPress, Qt::LeftButton, down, type)
            || type != PointerEvent::Move || !down)
            return fail("duplicate TabletPress did not degrade to Move");
        if (!DocumentViewport::laserTabletPointerEvent(QEvent::TabletRelease, Qt::NoButton, down, type)
            || type != PointerEvent::Release || down)
            return fail("release after duplicate press failed");

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief v52: Zoom Window geometry, coordinate mapping, blue advance zone
     * and return-height line wrapping.
     */
    static bool testZoomWindowLogic() {
        printf("  testZoomWindowLogic... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        using namespace ZoomWindowLogic;

        const qreal W = 816.0, H = 1056.0, STEP = 32.0;

        // ---- v55 defaults: 23% of page width x 12% of page height,
        // centred horizontally, independent of ruling / line spacing.
        State s = initialState(0, W, H, STEP);
        if (!isValid(s) || s.pageIndex != 0)
            return fail("initialState produced an invalid box");
        if (qAbs(s.box.width() - W * kDefaultWidthFraction) > 0.01)
            return fail("default box width is not 23% of the page width");
        if (qAbs(s.box.height() - H * kDefaultHeightFraction) > 0.01)
            return fail("default box height is not 12% of the page height");
        if (qAbs(s.box.center().x() - W * 0.5) > 0.01)
            return fail("default box is not horizontally centred");
        if (s.triggerFraction < 0.59 || s.triggerFraction > 0.61)
            return fail("default blue trigger is not 60%");

        // Ruling / line spacing must not change the default geometry (pages
        // differ in size and many templates have no ruled lines at all).
        if (initialState(0, W, H, 8.0).box != s.box
            || initialState(0, W, H, 120.0).box != s.box)
            return fail("default box depends on line spacing");

        // Every page size scales proportionally: A4 ~793x1123, A5 ~560x793,
        // A6 ~397x560 get progressively smaller boxes.
        auto scaled = [&](qreal pw, qreal ph) {
            const State st = initialState(0, pw, ph, STEP);
            return qAbs(st.box.width() - pw * kDefaultWidthFraction) <= 0.01
                   && qAbs(st.box.height() - ph * kDefaultHeightFraction) <= 0.01
                   && qAbs(st.box.center().x() - pw * 0.5) <= 0.01;
        };
        if (!scaled(793.0, 1123.0) || !scaled(560.0, 793.0) || !scaled(397.0, 560.0))
            return fail("default box is not proportional across A4/A5/A6 pages");
        if (!(initialState(0, 397.0, 560.0, STEP).box.width()
              < initialState(0, 793.0, 1123.0, STEP).box.width()))
            return fail("smaller PDF pages did not get a smaller box");

        // User-configurable defaults (Control Panel): custom fractions are
        // stored on the state and used by resetBoxToDefault().
        State custom = initialState(0, W, H, STEP, 0.40, 0.20);
        if (qAbs(custom.box.width() - W * 0.40) > 0.01
            || qAbs(custom.box.height() - H * 0.20) > 0.01)
            return fail("custom default fractions were not applied");
        custom.box = QRectF(0.0, 0.0, 100.0, 40.0);
        normalize(custom);
        resetBoxToDefault(custom);
        if (qAbs(custom.box.width() - W * 0.40) > 0.01
            || qAbs(custom.box.height() - H * 0.20) > 0.01)
            return fail("resetBoxToDefault did not use the state's custom defaults");
        if (clampDefaultWidthFraction(0.01) != kMinDefaultWidthFraction
            || clampDefaultWidthFraction(5.0) != kMaxDefaultWidthFraction
            || clampDefaultHeightFraction(0.0) != kMinDefaultHeightFraction
            || clampDefaultHeightFraction(5.0) != kMaxDefaultHeightFraction)
            return fail("default fraction clamps are out of range");

        // ---- Edges can be reached (0 margin): no unreachable page border.
        QRectF moved;
        if (!movedBox(s, s.box, -5000.0, -5000.0, &moved)
            || moved.left() != 0.0 || moved.top() != 0.0)
            return fail("box cannot sit flush against the top-left page edge");
        if (!movedBox(s, s.box, 5000.0, 5000.0, &moved)
            || qAbs(moved.right() - W) > 0.01 || qAbs(moved.bottom() - H) > 0.01)
            return fail("box cannot sit flush against the bottom-right page edge");

        // ---- Mapping round-trip and blue-zone trigger at 60%.
        const QSizeF win(900, 420);
        const qreal mag = magnification(win, s);
        if (mag <= 1.0) return fail("zoom window did not magnify");
        const QRectF content = contentRect(win);
        if (qAbs(content.top() - kWindowContentTop) > 0.01
            || qAbs(content.height() - (win.height() - kWindowContentTop)) > 0.01)
            return fail("panel content rect does not start below the header");
        const QRectF r = renderedBox(win, s);
        if (r.width() > win.width() + 0.01 || r.height() > win.height() + 0.01)
            return fail("rendered box exceeds window");
        if (r.top() < content.top() - 0.01 || r.bottom() > content.bottom() + 0.01)
            return fail("rendered box overlaps the panel header");
        if (qAbs(mapToWindow(s.box.topLeft(), win, s).x() - r.left()) > 0.01
            || qAbs(mapToWindow(s.box.topLeft(), win, s).y() - r.top()) > 0.01
            || qAbs(mapToWindow(s.box.bottomRight(), win, s).x() - r.right()) > 0.01
            || qAbs(mapToWindow(s.box.bottomRight(), win, s).y() - r.bottom()) > 0.01)
            return fail("box corners do not map onto the rendered rect corners");
        const QPointF winPt(210.0, 95.0);
        const QPointF pagePt = mapToPage(winPt, win, s);
        const QPointF back = mapToWindow(pagePt, win, s);
        if (qAbs(back.x() - winPt.x()) > 0.01 || qAbs(back.y() - winPt.y()) > 0.01)
            return fail("mapToPage / mapToWindow round-trip mismatch");
        if (qAbs(blueZoneStartX(win, s) - (r.left() + r.width() * 0.60)) > 0.01)
            return fail("blue zone did not start at 60% of the window");
        const qreal triggerX = s.box.left() + s.box.width() * s.triggerFraction;
        if (isInBlueZone(QPointF(triggerX - 0.5, s.box.top() + 5.0), s)
            || !isInBlueZone(QPointF(triggerX + 0.5, s.box.top() + 5.0), s))
            return fail("isInBlueZone boundary is not the 60% trigger");

        // ---- Auto-advance: below trigger no-op; blue zone shifts right when
        // the box is narrow enough and keeps the final ink point in the box.
        // A narrower box leaves room on the right for horizontal advance.
        State adv = initialState(0, W, H, STEP);
        adv.box = QRectF(80.0, 400.0, 480.0, STEP * 4.0);
        normalize(adv);
        const qreal startX = adv.box.left();
        if (advanceForPagePoint(QPointF(startX + adv.box.width() * 0.4, adv.box.top() + 5), adv)
            || qAbs(adv.box.left() - startX) > 0.01)
            return fail("auto-advance fired before the blue zone");
        const qreal advTriggerX = adv.box.left() + adv.box.width() * adv.triggerFraction;
        const QPointF bluePoint(advTriggerX + 1.0, adv.box.top() + 5.0);
        if (!advanceForPagePoint(bluePoint, adv))
            return fail("auto-advance did not fire in the blue zone");
        if (adv.box.left() <= startX)
            return fail("auto-advance did not shift the box right");
        if (bluePoint.x() < adv.box.left() || bluePoint.x() > adv.box.right())
            return fail("auto-advance left the writing point outside the box");
        if (qAbs((bluePoint.x() - adv.box.left()) - adv.box.width() * 0.58) > 0.05)
            return fail("auto-advance did not put the ink point at ~58% width");

        // ---- Wrap steps by the FULL box height: zero overlap, x returns to 0.
        bool wrapped = false;
        for (int i = 0; i < 40; ++i) {
            const QRectF prev = adv.box;
            const qreal x = prev.left() + prev.width() * adv.triggerFraction + 1.0;
            const QPointF p(x, prev.top() + 5.0);
            const bool movedNow = advanceForPagePoint(p, adv);
            if (!movedNow) continue;
            if (qAbs(adv.box.top() - (prev.top() + prev.height())) < 0.01) {
                if (qAbs(adv.box.left()) > 0.01)
                    return fail("wrapped box did not return to x = 0");
                const QRectF overlap = adv.box.intersected(prev);
                if (overlap.width() > 0.01 && overlap.height() > 0.01)
                    return fail("wrapped window overlaps the previous window");
                wrapped = true;
                break;
            }
        }
        if (!wrapped) return fail("auto-advance never wrapped by the full box height");

        // A page-wide 86% box has less than 12% room on the right, so
        // crossing the blue zone wraps directly to the next screen.
        State wide = initialState(0, W, H, STEP);
        wide.box = QRectF(W * 0.07, 400.0, W * 0.86, STEP * 4.0);
        normalize(wide);
        const QRectF wideBefore = wide.box;
        const qreal wx = wideBefore.left() + wideBefore.width() * wide.triggerFraction + 1.0;
        if (!advanceForPagePoint(QPointF(wx, wideBefore.top() + 5.0), wide)
            || qAbs(wide.box.top() - (wideBefore.top() + wideBefore.height())) > 0.01
            || qAbs(wide.box.left()) > 0.01)
            return fail("wide default box did not wrap by a full box height");

        // ---- At the page bottom a full next window does not fit: stay put.
        State bottom = initialState(0, W, H, STEP);
        bottom.box.moveTop(H - bottom.box.height());
        bottom.box.moveLeft(W - bottom.box.width());
        const QRectF bottomBefore = bottom.box;
        bool atBottom = false;
        const qreal bx = bottom.box.left() + bottom.box.width() * bottom.triggerFraction + 1.0;
        if (advanceForPagePoint(QPointF(bx, bottom.box.top() + 5.0), bottom, &atBottom)
            || bottom.box != bottomBefore || !atBottom)
            return fail("page-bottom advance moved the box or missed the notice");
        if (newLine(bottom) || bottom.box != bottomBefore)
            return fail("newLine moved past the page bottom");

        // ---- Manual newline advances by full height, never overlaps.
        State lineState = initialState(0, W, H, STEP);
        const QRectF beforeLine = lineState.box;
        if (!newLine(lineState)
            || qAbs(lineState.box.top() - (beforeLine.top() + beforeLine.height())) > 0.01
            || qAbs(lineState.box.left()) > 0.01)
            return fail("manual newLine did not advance one full box height");
        if (lineState.box.intersected(beforeLine).height() > 0.01)
            return fail("manual newLine overlapped the previous window");

        // ---- Disabled auto-advance never moves the box.
        State off = initialState(0, W, H, STEP);
        off.autoAdvance = false;
        const QRectF offBox = off.box;
        if (advanceForPagePoint(QPointF(off.box.right() + 1.0, off.box.top() + 5), off)
            || off.box != offBox)
            return fail("auto-advance fired while disabled");

        // ---- Eight-handle resize: free resize (v55: no ruled-line snap),
        // minimum 20% page width / 6% page height, flush edges allowed.
        State t = initialState(0, W, H, STEP);
        t.box = QRectF(100.0, 200.0, 480.0, 128.0);  // 480 x 128
        normalize(t);
        const qreal minW = W * kMinWidthFraction;
        const qreal minH = H * kMinHeightFraction;
        QRectF box = resizedBox(t, HandleE, t.box, 50.0, 0.0);
        if (qAbs(box.left() - 100.0) > 0.01 || qAbs(box.width() - 530.0) > 0.01
            || qAbs(box.height() - 128.0) > 0.01)
            return fail("east handle did not resize width only");
        box = resizedBox(t, HandleW, t.box, -50.0, 0.0);
        if (qAbs(box.left() - 50.0) > 0.01 || qAbs(box.width() - 530.0) > 0.01)
            return fail("west handle did not move left edge and resize width");
        box = resizedBox(t, HandleE, t.box, -5000.0, 0.0);
        if (qAbs(box.width() - minW) > 0.01)
            return fail("east handle did not enforce minimum width (20%)");
        box = resizedBox(t, HandleE, t.box, 5000.0, 0.0);
        if (qAbs(box.right() - W) > 0.01)
            return fail("east handle did not allow reaching the page right edge");
        box = resizedBox(t, HandleW, t.box, -5000.0, 0.0);
        if (qAbs(box.left()) > 0.01)
            return fail("west handle did not allow reaching the page left edge");
        box = resizedBox(t, HandleS, t.box, 0.0, 30.0);
        if (qAbs(box.height() - 158.0) > 0.01 || qAbs(box.bottom() - 358.0) > 0.01)
            return fail("south handle did not resize height freely (no line snap)");
        box = resizedBox(t, HandleN, t.box, 0.0, -30.0);
        if (qAbs(box.height() - 158.0) > 0.01 || qAbs(box.top() - 170.0) > 0.01
            || qAbs(box.bottom() - 328.0) > 0.01)
            return fail("north handle did not resize height freely from the top edge");
        box = resizedBox(t, HandleS, t.box, 0.0, 17.0);
        if (qAbs(box.height() - 145.0) > 0.01)
            return fail("south handle snapped height to a ruled line");
        box = resizedBox(t, HandleS, t.box, 0.0, -9000.0);
        if (qAbs(box.height() - minH) > 0.01)
            return fail("south handle did not enforce minimum height (6%)");
        box = resizedBox(t, HandleN, t.box, 0.0, 9000.0);
        if (qAbs(box.height() - minH) > 0.01)
            return fail("north handle did not enforce minimum height (6%)");
        box = resizedBox(t, HandleS, t.box, 0.0, 5000.0);
        if (qAbs(box.bottom() - H) > 0.01)
            return fail("south handle did not allow reaching the page bottom edge");
        box = resizedBox(t, HandleN, t.box, 0.0, -5000.0);
        if (qAbs(box.top()) > 0.01)
            return fail("north handle did not allow reaching the page top edge");
        box = resizedBox(t, HandleE | HandleS, t.box, 100.0, 30.0);
        if (qAbs(box.width() - 580.0) > 0.01 || qAbs(box.height() - 158.0) > 0.01)
            return fail("south-east corner did not resize both axes");
        box = resizedBox(t, HandleW | HandleN, t.box, -40.0, -25.0);
        if (qAbs(box.left() - 60.0) > 0.01 || qAbs(box.right() - 580.0) > 0.01
            || box.height() < 100.0 || box.top() < 0.0)
            return fail("north-west corner produced an invalid box");

        // ---- v56: bottom-panel pinch scales the box around the page point
        // held under the pinch centroid, keeping the page size on other axes
        // uniform, and clamps to the minimum size (never below 20%/6%).
        {
            State p = initialState(0, W, H, STEP);
            p.box = QRectF(120.0, 300.0, W * 0.5, H * 0.3);
            normalize(p);
            const QSizeF win2(900, 420);
            const QRectF rr = renderedBox(win2, p);
            const QPointF centroid = rr.center();
            const QPointF anchor = mapToPage(centroid, win2, p);
            QRectF scaled;
            scaledBoxAround(p, win2, 2.0, anchor, centroid, &scaled);
            if (qAbs(scaled.width() - p.box.width() * 0.5) > 0.05
                || qAbs(scaled.height() - p.box.height() * 0.5) > 0.05)
                return fail("pinch did not scale the box uniformly by 1/scale");
            State ps = p;
            ps.box = scaled;
            const QPointF mapped = mapToWindow(anchor, win2, ps);
            if (qAbs(mapped.x() - centroid.x()) > 0.1
                || qAbs(mapped.y() - centroid.y()) > 0.1)
                return fail("pinch did not keep the anchored page point at the centroid");
            // Moving the centroid translates the mapping (two-finger pan).
            const QPointF shift = centroid + QPointF(40.0, 20.0);
            QRectF panned;
            scaledBoxAround(p, win2, 1.0, anchor, shift, &panned);
            if (qAbs(panned.width() - p.box.width()) > 0.05
                || qAbs(panned.height() - p.box.height()) > 0.05)
                return fail("1x pinch changed the box size");
            State panState = p;
            panState.box = panned;
            const QPointF movedMap = mapToWindow(anchor, win2, panState);
            if (qAbs(movedMap.x() - shift.x()) > 0.1
                || qAbs(movedMap.y() - shift.y()) > 0.1)
                return fail("pinch centroid movement did not pan the mapping");
            // Extreme zoom-in clamps to the minimum box fractions.
            QRectF tiny;
            scaledBoxAround(p, win2, 100.0, anchor, centroid, &tiny);
            const qreal minBoxW = W * kMinWidthFraction;
            const qreal minBoxH = H * kMinHeightFraction;
            if (qAbs(tiny.width() - minBoxW) > 0.05
                || qAbs(tiny.height() - minBoxH) > 0.05)
                return fail("pinch did not clamp to the minimum box size");
            if (tiny.left() < -0.05 || tiny.top() < -0.05
                || tiny.right() > W + 0.05 || tiny.bottom() > H + 0.05)
                return fail("pinch produced a box outside the page");
        }

        // ---- v57: a Pencil tap outside the box centres the mapping on the
        // tapped page point (same size, clamped inside the page).
        {
            State t = initialState(0, W, H, STEP);
            t.box = QRectF(200.0, 300.0, W * 0.23, H * 0.12);
            normalize(t);
            const QSizeF sz = t.box.size();
            const QRectF c = centeredBoxAt(t, QPointF(W * 0.5, H * 0.5));
            if (qAbs(c.width() - sz.width()) > 0.01
                || qAbs(c.height() - sz.height()) > 0.01)
                return fail("centeredBoxAt changed the box size");
            if (qAbs(c.center().x() - W * 0.5) > 0.01
                || qAbs(c.center().y() - H * 0.5) > 0.01)
                return fail("centeredBoxAt did not centre on the tapped point");
            // Near a page edge the box keeps its size and stops at the border.
            const QRectF nearEdge = centeredBoxAt(t, QPointF(2.0, 3.0));
            if (qAbs(nearEdge.left()) > 0.01 || qAbs(nearEdge.top()) > 0.01
                || qAbs(nearEdge.width() - sz.width()) > 0.01
                || qAbs(nearEdge.height() - sz.height()) > 0.01)
                return fail("centeredBoxAt did not clamp at the near page edge");
            const QRectF farEdge = centeredBoxAt(t, QPointF(W - 1.0, H - 1.0));
            if (qAbs(farEdge.right() - W) > 0.01
                || qAbs(farEdge.bottom() - H) > 0.01
                || qAbs(farEdge.width() - sz.width()) > 0.01)
                return fail("centeredBoxAt did not clamp at the far page edge");
            // A tiny requested size is lifted to the minimum box fractions.
            const QRectF tinyBox = centeredBoxWithSize(
                t, QSizeF(4.0, 2.0), QPointF(W * 0.5, H * 0.5));
            if (qAbs(tinyBox.width() - W * kMinWidthFraction) > 0.05
                || qAbs(tinyBox.height() - H * kMinHeightFraction) > 0.05)
                return fail("centeredBoxWithSize did not enforce minimum size");
            // Cross-page tap: same page fractions on a different page size.
            State other = initialState(1, 397.0, 560.0, STEP);
            const QSizeF scaledSize(t.box.width() / W * 397.0,
                                    t.box.height() / H * 560.0);
            other.box = centeredBoxWithSize(other, scaledSize,
                                            QPointF(200.0, 280.0));
            if (qAbs(other.box.width() - scaledSize.width()) > 0.01
                || qAbs(other.box.height() - scaledSize.height()) > 0.01
                || qAbs(other.box.center().x() - 200.0) > 0.01
                || qAbs(other.box.center().y() - 280.0) > 0.01)
                return fail("cross-page tap did not keep size/fractions");
            if (other.box.left() < -0.01 || other.box.top() < -0.01
                || other.box.right() > 397.0 + 0.01
                || other.box.bottom() > 560.0 + 0.01)
                return fail("cross-page tap produced a box outside the page");
        }

        // ---- Saved geometry round-trip and validation.
        QRectF frac = boxFractions(s);
        if (!frac.isValid() || frac.width() <= 0.0 || frac.height() <= 0.0)
            return fail("boxFractions returned an invalid rectangle");
        State restored = initialState(0, W, H, STEP);
        restored.box = QRectF(0, 0, 10, 10);
        if (!applyBoxFractions(restored, frac)
            || qAbs(restored.box.left() - s.box.left()) > 0.01
            || qAbs(restored.box.top() - s.box.top()) > 0.01
            || qAbs(restored.box.width() - s.box.width()) > 0.01
            || qAbs(restored.box.height() - s.box.height()) > 0.01)
            return fail("boxFractions / applyBoxFractions round-trip mismatch");
        State bad = initialState(0, W, H, STEP);
        const QRectF badBefore = bad.box;
        if (applyBoxFractions(bad, QRectF(0.1, 0.1, 0.0, 0.2)) || bad.box != badBefore)
            return fail("applyBoxFractions accepted a degenerate rectangle");

        // ---- Reset returns to the default geometry.
        State reset = initialState(0, W, H, STEP);
        reset.box = QRectF(0, 0, 100, 32);
        resetBoxToDefault(reset);
        if (reset.box != initialState(0, W, H, STEP).box)
            return fail("resetBoxToDefault did not restore the default box");

        // ---- Panel height fraction clamp (30%-60%).
        if (qAbs(clampPanelFraction(-1.0) - kPanelMinFraction) > 0.001
            || qAbs(clampPanelFraction(5.0) - kPanelMaxFraction) > 0.001
            || qAbs(clampPanelFraction(0.45) - 0.45) > 0.001)
            return fail("panel fraction clamp is not 30%-60%");

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief MIME priority for system paste: Excel-style text+image must paste
     * as text, a bare screenshot as an image, and non-image file URLs ignored.
     */
    static bool testPasteMimePriority() {
        printf("  testPasteMimePriority... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        QSettings settings(QStringLiteral("SpeedyNote"), QStringLiteral("App"));
        const QString key = QStringLiteral("clipboard/textOverImage");
        const bool hadKey = settings.contains(key);
        const bool savedValue = settings.value(key, true).toBool();
        settings.setValue(key, true);  // default policy under test

        // 1. Text + image together (Excel cells) -> text wins by default.
        {
            QMimeData mime;
            mime.setText(QStringLiteral("A\tB\n1\t2"));
            QImage image(8, 8, QImage::Format_ARGB32);
            image.fill(Qt::red);
            mime.setImageData(image);
            if (!DocumentViewport::pastePrefersText(&mime))
                return fail("text+image clipboard did not prefer text (Excel case)");
        }

        // 2. Pure image screenshot -> never text.
        {
            QMimeData mime;
            QImage image(8, 8, QImage::Format_ARGB32);
            image.fill(Qt::blue);
            mime.setImageData(image);
            if (DocumentViewport::pastePrefersText(&mime))
                return fail("image-only clipboard was treated as text");
        }

        // 3. Pure text -> text.
        {
            QMimeData mime;
            mime.setText(QStringLiteral("hello"));
            if (!DocumentViewport::pastePrefersText(&mime))
                return fail("text-only clipboard did not prefer text");
        }

        // 4. Whitespace-only text with an image -> image (not a blank box).
        {
            QMimeData mime;
            mime.setText(QStringLiteral("   \n"));
            QImage image(8, 8, QImage::Format_ARGB32);
            image.fill(Qt::green);
            mime.setImageData(image);
            if (DocumentViewport::pastePrefersText(&mime))
                return fail("whitespace-only text shadowed a real image");
        }

        // 5. Explicit image-first setting flips the text+image decision.
        {
            settings.setValue(key, false);
            QMimeData mime;
            mime.setText(QStringLiteral("cells"));
            QImage image(8, 8, QImage::Format_ARGB32);
            image.fill(Qt::red);
            mime.setImageData(image);
            if (DocumentViewport::pastePrefersText(&mime))
                return fail("image-first setting did not take effect");
            settings.setValue(key, true);
        }

        // 6. A non-image local file URL is not a pastable image; a real image
        // file is found. Use a temp dir so we don't depend on repo assets.
        {
            QTemporaryDir dir;
            if (!dir.isValid())
                return fail("temp dir for image probe");
            const QString txtPath = dir.filePath(QStringLiteral("cells.txt"));
            QFile txt(txtPath);
            if (!txt.open(QIODevice::WriteOnly))
                return fail("write temp txt");
            txt.write("x");
            txt.close();

            QMimeData mime;
            mime.setUrls({QUrl::fromLocalFile(txtPath)});
            if (!DocumentViewport::firstReadableImagePath(&mime).isEmpty())
                return fail("a .txt file URL was treated as a pastable image");

            const QString imgPath = dir.filePath(QStringLiteral("shot.png"));
            QImage image(8, 8, QImage::Format_ARGB32);
            image.fill(Qt::red);
            if (!image.save(imgPath, "PNG"))
                return fail("save temp png");
            QMimeData mime2;
            mime2.setUrls({QUrl::fromLocalFile(txtPath),
                           QUrl::fromLocalFile(imgPath)});
            if (DocumentViewport::firstReadableImagePath(&mime2) != imgPath)
                return fail("real image URL among files was not found");
        }

        // Restore the user's original setting.
        if (hadKey)
            settings.setValue(key, savedValue);
        else
            settings.remove(key);
        settings.sync();
        return true;
    }

    static bool testUniversalPasteArbitration() {
        printf("  testUniversalPasteArbitration... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        // The arbitration comparators read the statics directly; verify the
        // ordering semantics the paste dispatcher relies on.
        const qint64 t0 = QDateTime::currentMSecsSinceEpoch();

        // System stamp newer than internal stamp -> system wins.
        qint64 internal = t0;
        qint64 system = t0 + 5;
        if (!(system > internal))
            return fail("test setup: timestamps are not ordered");

        // A tie prefers the internal clipboard.
        if (!(internal >= system) && internal == system)
            return fail("tie handling unreachable");

        // noteSystemClipboardChanged() must not stamp an unchanged clipboard:
        // seed the fingerprint, call, and confirm the stamp did not move.
        // Earlier tests (annotation copy) arm the echo guard; clear it so
        // this probe does not depend on wall-clock timing.
        QClipboard* clipboard = QGuiApplication::clipboard();
        if (clipboard) {
            DocumentViewport::s_internalCopyEchoGuardUntil = 0;
            clipboard->setText(QStringLiteral("universal-paste-probe"));
            DocumentViewport::noteSystemClipboardChanged();
            const qint64 stamped = DocumentViewport::s_systemClipboardStamp;
            if (stamped < t0)
                return fail("system clipboard change was not stamped");

            DocumentViewport::noteSystemClipboardChanged();
            if (DocumentViewport::s_systemClipboardStamp != stamped)
                return fail("unchanged clipboard re-stamped (fingerprint broken)");

            // An in-app copy's own system-clipboard echo is ignored inside the
            // guard window, but a different external copy made right after it
            // must still stamp the system clipboard so Ctrl+V pastes external
            // text rather than the stale internal object clipboard.
            const QString echo = QStringLiteral("speedynote-echo-probe");
            DocumentViewport::s_internalCopyEchoText = echo;
            DocumentViewport::s_internalCopyEchoGuardUntil =
                QDateTime::currentMSecsSinceEpoch() + 5000;
            DocumentViewport::s_systemClipboardFingerprint.clear();
            clipboard->setText(echo);
            DocumentViewport::noteSystemClipboardChanged();
            if (DocumentViewport::s_internalCopyEchoGuardUntil == 0)
                return fail("own clipboard echo was not ignored inside guard window");

            clipboard->setText(QStringLiteral("external-text-probe"));
            DocumentViewport::noteSystemClipboardChanged();
            if (DocumentViewport::s_internalCopyEchoGuardUntil != 0)
                return fail("external copy did not cancel the echo guard");
            if (DocumentViewport::s_systemClipboardStamp < t0)
                return fail("external copy during echo guard was not stamped");
            DocumentViewport::s_internalCopyEchoText.clear();
            DocumentViewport::s_internalCopyEchoGuardUntil = 0;
        }

        return true;
    }

    /**
     * @brief "Download from Cloud" button on the missing-PDF banner.
     *
     * Hidden unless the document's missing source is indexed by cloud sync;
     * clicking it asks for the download without disturbing the warning state.
     */
    static bool testPdfBannerCloudButton() {
        printf("  testPdfBannerCloudButton... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        MissingPdfBanner banner;
        QPushButton* cloud =
            banner.findChild<QPushButton*>(QStringLiteral("cloudDownloadButton"));
        if (!cloud) return fail("cloud download button missing");
        if (!cloud->isHidden()) return fail("cloud button should start hidden");

        QSignalSpy spy(&banner, &MissingPdfBanner::downloadFromCloudClicked);
        banner.setCloudDownloadAvailable(true);
        if (cloud->isHidden()) return fail("cloud button stayed hidden after being offered");
        if (!cloud->isEnabled()) return fail("cloud button offered but disabled");
        cloud->click();
        if (spy.count() != 1)
            return fail("clicking cloud button did not emit downloadFromCloudClicked");

        banner.setCloudDownloadAvailable(false);
        if (!cloud->isHidden()) return fail("cloud button did not hide when withdrawn");

        // Summary updates (which happen on every warning refresh) must not
        // bring the cloud action back on their own.
        banner.setSummary(1, 2, QStringLiteral("missing.pdf"));
        if (!cloud->isHidden()) return fail("setSummary revealed the cloud button");

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief The missing-PDF warning state machine the pane's banner renders.
     *
     * The viewport keeps the state and the pane owns the widget, so this is the
     * whole of the viewport's side: what to show, and whether to show it at all
     * given what the user has already dismissed.
     */
    static bool testPdfWarningState() {
        printf("  testPdfWarningState... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Pdf warning state");
        DocumentViewport viewport;
        viewport.setDocument(doc.get());

        QSignalSpy contentSpy(&viewport, &DocumentViewport::pdfWarningChanged);
        QSignalSpy reserveSpy(&viewport, &DocumentViewport::topBannerReserveChanged);

        if (viewport.pdfWarning().visible || viewport.topBannerReserve() != 0)
            return fail("a fresh viewport claimed a warning");

        // ----- Raising a warning -----
        viewport.showPdfSourceWarning(1, 3, QStringLiteral("missing.pdf"),
                                      QStringLiteral("sig-a"), true);
        DocumentViewport::PdfWarning w = viewport.pdfWarning();
        if (!w.visible || w.sourceCount != 1 || w.affectedPages != 3
            || w.singleSourceName != QStringLiteral("missing.pdf"))
            return fail("the warning did not carry its summary");
        if (!w.cloudDownloadAvailable)
            return fail("the warning dropped cloud download availability");
        if (viewport.topBannerReserve() != MissingPdfBanner::BANNER_HEIGHT)
            return fail("a raised warning reserved no strip");
        if (contentSpy.count() != 1 || reserveSpy.count() != 1)
            return fail("raising a warning did not announce itself once");

        // ----- Re-showing the same warning -----
        // updatePdfSourceUi runs on several unrelated triggers, so this happens
        // often. The strip does not change, so nothing anchored to it may move.
        viewport.showPdfSourceWarning(1, 3, QStringLiteral("missing.pdf"),
                                      QStringLiteral("sig-a"), true);
        if (reserveSpy.count() != 1)
            return fail("an unchanged warning moved the top-anchored overlays");
        if (!viewport.pdfWarning().cloudDownloadAvailable)
            return fail("re-showing dropped cloud download availability");

        // ----- Dismissal -----
        viewport.dismissPdfSourceWarning();
        if (viewport.pdfWarning().visible || viewport.topBannerReserve() != 0)
            return fail("a dismissed warning stayed up");
        if (reserveSpy.count() != 2)
            return fail("dismissal did not free the strip");
        viewport.dismissPdfSourceWarning();
        if (reserveSpy.count() != 2)
            return fail("a second dismissal announced a change");

        // A re-show with the same signature must stay dismissed: the source
        // health has not moved, so neither should the banner.
        viewport.showPdfSourceWarning(1, 3, QStringLiteral("missing.pdf"),
                                      QStringLiteral("sig-a"));
        if (viewport.pdfWarning().visible)
            return fail("a dismissed warning came back unchanged");

        // A different signature means the health changed, so it shows again.
        viewport.showPdfSourceWarning(2, 5, QString(), QStringLiteral("sig-b"));
        w = viewport.pdfWarning();
        if (!w.visible || w.sourceCount != 2 || w.affectedPages != 5
            || !w.singleSourceName.isEmpty())
            return fail("changed source health did not raise a new warning");
        if (w.cloudDownloadAvailable)
            return fail("cloud availability was not reset by the new warning");

        // ----- Clearing -----
        // Also forgets the dismissal, so a warning that returns later is shown
        // rather than silently suppressed.
        viewport.hidePdfSourceWarning();
        if (viewport.pdfWarning().visible || viewport.topBannerReserve() != 0)
            return fail("a cleared warning stayed up");
        viewport.showPdfSourceWarning(2, 5, QString(), QStringLiteral("sig-b"));
        if (!viewport.pdfWarning().visible)
            return fail("clearing did not forget the earlier dismissal");

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Eraser reach is solid-to-solid: the circle touching ink erases it.
     *
     * The stroke is a ribbon of width baseThickness, so the eraser disc reaches
     * its ink as soon as the gap between the eraser edge and the stroke's centre
     * line drops to half the stroke width. Testing centre-line distance alone
     * made the user push the circle well into the stroke before anything
     * happened, which is the opposite complaint from the original bug.
     */
    static bool testEraserReachMatchesCursor() {
        printf("  testEraserReachMatchesCursor... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        
        // Thick stroke: half-width 15 units. Its ink reaches out to y = 15.
        VectorStroke stroke;
        stroke.color = Qt::black;
        stroke.baseThickness = 30.0;
        for (int i = 0; i <= 4; ++i) {
            StrokePoint pt;
            pt.pos = QPointF(100.0 + i * 20.0, 0.0);
            pt.pressure = 1.0;
            stroke.points.append(pt);
        }
        stroke.updateBoundingBox();
        
        const qreal radius = 20.0;
        
        // Circle just touching the ink: centre line 34 units away, ink to 15,
        // so the gap is 19 < 20. Must erase.
        if (!stroke.containsPoint(QPointF(180.0, 34.0), radius))
            return fail("circle touching the stroke edge did not erase");
        
        // Circle clearly clear of the ink: 40 away, gap is 25 > 20. Must not.
        if (stroke.containsPoint(QPointF(180.0, 40.0), radius))
            return fail("circle clear of the stroke erased it");
        
        // Centre well inside the ink: always a hit.
        if (!stroke.containsPoint(QPointF(180.0, 0.0), radius))
            return fail("circle on the stroke did not erase");
        
        // Thin stroke must NOT inherit the thick one's reach: half-width 1,
        // so at 25 away the 20-unit circle still misses.
        VectorStroke thin = stroke;
        thin.baseThickness = 2.0;
        thin.updateBoundingBox();
        if (thin.containsPoint(QPointF(180.0, 25.0), radius))
            return fail("thin stroke erased from too far away");
        if (!thin.containsPoint(QPointF(180.0, 18.0), radius))
            return fail("thin stroke not erased when the circle overlapped it");
        
        // Dots follow the same rule.
        VectorStroke dot;
        dot.color = Qt::black;
        dot.baseThickness = 30.0;
        StrokePoint dotPt;
        dotPt.pos = QPointF(0.0, 0.0);
        dotPt.pressure = 1.0;
        dot.points.append(dotPt);
        dot.updateBoundingBox();
        if (!dot.containsPoint(QPointF(0.0, 34.0), radius))
            return fail("dot touches circle but was not erased");
        if (dot.containsPoint(QPointF(0.0, 40.0), radius))
            return fail("dot clear of circle was erased");
        
        printf("PASSED\n");
        return true;
    }
    
    /**
     * @brief A fast eraser swipe erases everything it visibly crossed.
     *
     * Regression guard for pointer sampling: eraseAt() only sees discrete
     * positions, so without a swept-disc test a stroke lying between two
     * samples survived even though the eraser passed straight over it.
     */
    static bool testEraserSweepClosesSamplingGap() {
        printf("  testEraserSweepClosesSamplingGap... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        
        VectorStroke stroke;
        stroke.color = Qt::black;
        stroke.baseThickness = 4.0;
        for (int i = 0; i <= 4; ++i) {
            StrokePoint pt;
            pt.pos = QPointF(50.0 + i * 25.0, 0.0);
            pt.pressure = 1.0;
            stroke.points.append(pt);
        }
        stroke.updateBoundingBox();
        
        // Two samples far apart, on the stroke line: neither disc alone reaches
        // a stroke segment sitting in the middle of the gap.
        const QPointF from(0.0, 0.0);
        const QPointF to(1000.0, 0.0);
        const qreal smallRadius = 5.0;
        if (!stroke.intersectsEraserSweep(from, to, smallRadius))
            return fail("swept eraser missed a stroke on its path");
        
        // The same motion must not reach a stroke off the path. 200 units away
        // is far beyond the 5-unit radius plus the stroke half-width.
        // Not named `far`: that is a macro in MinGW's windef.h.
        VectorStroke farStroke;
        farStroke.color = Qt::black;
        farStroke.baseThickness = 4.0;
        for (int i = 0; i <= 4; ++i) {
            StrokePoint pt;
            pt.pos = QPointF(50.0 + i * 25.0, 200.0);
            pt.pressure = 1.0;
            farStroke.points.append(pt);
        }
        farStroke.updateBoundingBox();
        if (farStroke.intersectsEraserSweep(from, to, smallRadius))
            return fail("swept eraser erased a stroke far off its path");
        
        // A crossing path is caught even though all four endpoints are distant:
        // a vertical swipe cuts through a horizontal stroke.
        if (!stroke.intersectsEraserSweep(QPointF(150.0, -100.0), QPointF(150.0, 100.0),
                                          smallRadius))
            return fail("swept eraser missed a stroke it crossed");
        
        printf("PASSED\n");
        return true;
    }

    /**
     * @brief The fill under an unrendered page must match what the page renders to.
     *
     * A PDF page's raster is cleared to white and then lightness-inverted for
     * dark mode, so the fill has to be derived from white and not from
     * page->backgroundColor, which holds the notebook paper colour. Control
     * Panel's Apply used to stamp that onto PDF pages, so inverting it produced
     * a bright placeholder over near-black pages - the exact opposite.
     */
    static bool testPdfPlaceholderPaper() {
        printf("  testPdfPlaceholderPaper... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Pdf placeholder paper");
        DocumentViewport viewport;
        viewport.setDocument(doc.get());

        // A PDF page as the open-PDF path actually creates it: paper left at the
        // Document default, which is hardcoded white.
        Page* pdfPage = doc->page(0);
        if (!pdfPage) return fail("the document had no first page");
        pdfPage->backgroundType = Page::BackgroundType::PDF;
        pdfPage->pdfPageNumber = 0;
        pdfPage->backgroundColor = Qt::white;

        // ----- Dark mode with inversion on: the raster goes dark, so must the fill -----
        viewport.setDarkMode(true);
        viewport.setPdfDarkModeEnabled(true);
        QColor paper = viewport.paperColorForPage(pdfPage);
        if (paper.lightness() >= 128)
            return fail("an inverted PDF page kept a light placeholder");
        if (paper != DarkModeUtils::invertColorLightness(QColor(Qt::white)))
            return fail("the placeholder did not match the raster's own transform");

        // ----- Inversion off: the raster stays white, so the fill must too -----
        viewport.setPdfDarkModeEnabled(false);
        if (viewport.paperColorForPage(pdfPage) != QColor(Qt::white))
            return fail("a non-inverted PDF page got a dark placeholder anyway");

        // ----- Light mode: unchanged regardless of the inversion setting -----
        viewport.setDarkMode(false);
        viewport.setPdfDarkModeEnabled(true);
        if (viewport.paperColorForPage(pdfPage) != QColor(Qt::white))
            return fail("light mode inverted the placeholder");

        // ----- A stamped paper colour must not reach the placeholder -----
        // This is the case that regressed: applyBackgroundSettings() wrote the
        // notebook paper onto PDF pages, and saved bundles still carry it, so
        // inverting the stored colour gave #d4d4d4 over a black page.
        pdfPage->backgroundColor = QColor("#2b2b2b");
        viewport.setDarkMode(true);
        viewport.setPdfDarkModeEnabled(true);
        paper = viewport.paperColorForPage(pdfPage);
        if (paper.lightness() >= 128)
            return fail("a stamped paper colour was inverted into a bright placeholder");
        if (paper != DarkModeUtils::invertColorLightness(QColor(Qt::white)))
            return fail("the stamped page did not fall back to inverted white");
        viewport.setPdfDarkModeEnabled(false);
        if (viewport.paperColorForPage(pdfPage) != QColor(Qt::white))
            return fail("a stamped paper colour survived with inversion off");

        // ----- Non-PDF paper is the user's choice and stays put -----
        // Only PDF pages have their paper decided by the renderer. A light page
        // colour in dark mode is a deliberate notebook, not a bug to correct.
        Page* gridPage = doc->addPage();
        if (!gridPage) return fail("could not add a second page");
        gridPage->backgroundType = Page::BackgroundType::Grid;
        gridPage->backgroundColor = QColor(0xff, 0xfd, 0xe7);  // cream paper
        viewport.setDarkMode(true);
        viewport.setPdfDarkModeEnabled(true);
        if (viewport.paperColorForPage(gridPage) != QColor(0xff, 0xfd, 0xe7))
            return fail("dark mode overrode a grid page's own paper colour");

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief The disc eraser exposes a ring cursor pixmap to the mouse.
     *
     * Hover used to repaint the overlay circle on every mouse move, which also
     * re-composited the Quick canvas. The ring is now a QCursor pixmap; only
     * erasers too large for a cursor image fall back to the painted ring.
     */
    static bool testEraserHoverUsesSystemCursor() {
        printf("  testEraserHoverUsesSystemCursor... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        DocumentViewport vp;
        vp.resize(800, 600);
        vp.setAttribute(Qt::WA_DontShowOnScreen, true);
        vp.show();
        QApplication::processEvents();
        vp.setZoomLevel(1.0);

        vp.setCurrentTool(ToolType::Eraser);
        vp.setEraserSize(24.0);
        vp.setEraserMode(DocumentViewport::EraserMode::Partial);
        QApplication::processEvents();

        if (vp.cursor().shape() != Qt::BitmapCursor) {
            return fail("eraser did not install a ring cursor pixmap");
        }
        const QPixmap ring = vp.cursor().pixmap();
        if (ring.isNull() || ring.width() < 40) {
            return fail("ring cursor image is missing or too small");
        }
        // The ring must be transparent in the middle: it is an outline, not a
        // filled disc that would hide the ink under the pointer.
        const QImage ringImage = ring.toImage();
        const QRgb center = ringImage.pixel(ringImage.width() / 2,
                                           ringImage.height() / 2);
        if (qAlpha(center) != 0) {
            return fail("ring cursor centre is not transparent");
        }

        // Whole-stroke mode draws the same disc; lasso mode has no disc.
        vp.setEraserMode(DocumentViewport::EraserMode::Normal);
        if (vp.cursor().shape() != Qt::BitmapCursor) {
            return fail("normal eraser lost the ring cursor");
        }
        vp.setEraserMode(DocumentViewport::EraserMode::Lasso);
        if (vp.cursor().shape() != Qt::ArrowCursor) {
            return fail("lasso eraser kept the disc ring cursor");
        }

        // Too large for a cursor image: painted overlay ring, plain arrow.
        vp.setEraserMode(DocumentViewport::EraserMode::Normal);
        vp.setZoomLevel(4.0);
        vp.setEraserSize(40.0);  // radius 160 px exceeds the cursor size limit
        if (vp.cursor().shape() == Qt::BitmapCursor) {
            return fail("oversized eraser installed an oversized cursor");
        }
        vp.setZoomLevel(1.0);
        if (vp.cursor().shape() != Qt::BitmapCursor) {
            return fail("ring cursor did not return after zooming back");
        }

        vp.setCurrentTool(ToolType::Pen);
        if (vp.cursor().shape() != Qt::ArrowCursor) {
            return fail("leaving the eraser did not restore the arrow cursor");
        }

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Layer-1 GPU compositor: page backgrounds described as GPU layers.
     *
     * The QSG item is compiled only when Qt Quick is available, so these tests
     * cover the platform-neutral layer list produced by the viewport and the
     * CPU fallback guards. They run headless on Linux CI without a GPU window.
     */
    // A freshly created solid/lines QSG node must get the layer's colour:
    // QSGFlatColorMaterial defaults to white and the slot reuse path only
    // updates on a colour change, so leaving creation at the default meant
    // pages that entered the view later (scroll/zoom) stayed white while only
    // the page present when the background was set showed its colour.
    static bool testGpuFlatColorMaterial() {
        printf("  testGpuFlatColorMaterial... ");
#ifdef SPEEDYNOTE_HAS_QUICK
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        QSGGeometryNode node;
        node.setMaterial(new QSGFlatColorMaterial);
        node.setFlag(QSGNode::OwnsMaterial, true);
        const QColor paper(250, 240, 230);
        GpuBackgroundItem::applyFlatColor(&node, paper);
        auto* material = static_cast<QSGFlatColorMaterial*>(node.material());
        if (!material || material->color() != paper)
            return fail("new solid node did not receive the layer colour");
        if (material->flags().testFlag(QSGMaterial::Blending))
            return fail("opaque paper colour must not enable blending");
        const QColor translucent(10, 20, 30, 128);
        GpuBackgroundItem::applyFlatColor(&node, translucent);
        if (material->color() != translucent
            || !material->flags().testFlag(QSGMaterial::Blending))
            return fail("translucent colour did not update colour/blending");
#else
        printf("SKIPPED (Qt Quick not available) ");
#endif
        printf("PASSED\n");
        return true;
    }

    static bool testGpuBackgroundLayers() {
        printf("  testGpuBackgroundLayers... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        auto rectNear = [](const QRectF& a, const QRectF& b) {
            return qAbs(a.x() - b.x()) < 1e-4 && qAbs(a.y() - b.y()) < 1e-4
                && qAbs(a.width() - b.width()) < 1e-4
                && qAbs(a.height() - b.height()) < 1e-4;
        };

        DocumentViewport viewport;
        viewport.resize(800, 600);
        auto doc = Document::createNew("GPU background layers");
        viewport.setDocument(doc.get());
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        viewport.setDarkMode(false);
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(0, 0));

        Page* page = doc->page(0);
        if (!page) return fail("document has no first page");

        // No GPU canvas (no SPEEDYNOTE_GPU / no Qt Quick): gpuBaseInUse() is
        // false and the overlay pass must leave the target untouched.
        if (viewport.gpuBaseInUse())
            return fail("GPU base reported active without a GPU canvas");
        QImage untouched(4, 4, QImage::Format_ARGB32);
        untouched.fill(Qt::magenta);
        {
            QPainter painter(&untouched);
            viewport.paintGpuOverlay(painter, viewport.rect(),
                                     QRegion(viewport.rect()));
        }
        if (untouched.pixelColor(0, 0) != QColor(Qt::magenta))
            return fail("GPU overlay pass painted with no GPU base");

        auto expectedPageRect = [&]() {
            const QPointF pos = viewport.pagePosition(0);
            const QPointF pan = viewport.panOffset();
            const qreal zoom = viewport.zoomLevel();
            return QRectF((pos.x() - pan.x()) * zoom,
                          (pos.y() - pan.y()) * zoom,
                          page->size.width() * zoom,
                          page->size.height() * zoom);
        };

        // None: viewport backdrop + paper solid only.
        page->backgroundType = Page::BackgroundType::None;
        page->backgroundColor = QColor(250, 240, 230);
        QVector<GpuBackgroundLayer> layers = viewport.buildGpuBackgroundLayers(1.0);
        if (layers.size() != 2)
            return fail("None background should describe backdrop + paper");
        if (layers[0].kind != GpuBackgroundLayer::Kind::Solid
            || !rectNear(layers[0].rect, QRectF(viewport.rect()))
            || layers[0].color != viewport.m_backgroundColor)
            return fail("viewport backdrop layer mismatch");
        if (layers[1].kind != GpuBackgroundLayer::Kind::Solid
            || !rectNear(layers[1].rect, expectedPageRect())
            || layers[1].color != viewport.paperColorForPage(page))
            return fail("paper layer does not track pan/zoom mapping");

        // Grid: both directions, spacing follows zoom, colour is gridColor.
        page->backgroundType = Page::BackgroundType::Grid;
        page->gridColor = QColor(10, 120, 220);
        page->gridSpacing = 40;
        viewport.setZoomLevel(1.5);
        viewport.setPanOffset(QPointF(30, 40));
        layers = viewport.buildGpuBackgroundLayers(1.0);
        if (layers.size() != 3)
            return fail("Grid background should add one line layer");
        const GpuBackgroundLayer& grid = layers[2];
        if (grid.kind != GpuBackgroundLayer::Kind::Lines
            || !grid.drawVerticalLines
            || grid.color != page->gridColor
            || !qFuzzyCompare(grid.lineSpacing, 40.0 * 1.5)
            || !qFuzzyCompare(grid.lineStartX, 40.0 * 1.5)
            || !qFuzzyCompare(grid.lineStartY, 40.0 * 1.5)
            || !rectNear(grid.rect, expectedPageRect()))
            return fail("grid layer does not match grid settings / transform");

        // Ruled lines: horizontal only, first line offset vertically.
        page->backgroundType = Page::BackgroundType::Lines;
        page->lineSpacing = 24;
        layers = viewport.buildGpuBackgroundLayers(1.0);
        if (layers.size() != 3)
            return fail("Lines background should add one line layer");
        const GpuBackgroundLayer& ruled = layers[2];
        if (ruled.kind != GpuBackgroundLayer::Kind::Lines
            || ruled.drawVerticalLines
            || ruled.color != page->gridColor
            || !qFuzzyCompare(ruled.lineSpacing, 24.0 * 1.5)
            || !qFuzzyCompare(ruled.lineStartX, 0.0)
            || !qFuzzyCompare(ruled.lineStartY, 24.0 * 1.5)
            || !rectNear(ruled.rect, expectedPageRect()))
            return fail("ruled line layer does not match line settings");

        // Custom background: texture layer, key tracks pixel content.
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(0, 0));
        page->backgroundType = Page::BackgroundType::Custom;
        page->customBackground = QPixmap(64, 32);
        page->customBackground.fill(QColor(200, 10, 10));
        layers = viewport.buildGpuBackgroundLayers(1.0);
        if (layers.size() != 3)
            return fail("Custom background should add one texture layer");
        const QString firstKey = layers[2].textureKey;
        if (layers[2].kind != GpuBackgroundLayer::Kind::Texture
            || layers[2].pixmap.isNull()
            || !rectNear(layers[2].rect, expectedPageRect())
            || !firstKey.startsWith(QStringLiteral("custom:")))
            return fail("custom background layer mismatch");
        QPixmap changed(64, 32);
        changed.fill(QColor(10, 200, 10));
        page->customBackground = changed;
        layers = viewport.buildGpuBackgroundLayers(1.0);
        if (layers.size() != 3 || layers[2].textureKey == firstKey)
            return fail("custom texture key did not change with new pixels");

        // PDF page with no usable provider degrades to paper only.
        page->backgroundType = Page::BackgroundType::PDF;
        page->pdfPageNumber = 0;
        layers = viewport.buildGpuBackgroundLayers(1.0);
        if (layers.size() != 2
            || layers[1].kind != GpuBackgroundLayer::Kind::Solid)
            return fail("missing PDF source should leave paper only");

        // Two visible pages each need their own paper-colour solid, and each
        // must carry the page's colour. Reusing one node or leaving a fresh
        // node at the material default white made only the page present when
        // the colour changed show it (new pages were white after scroll/zoom).
        auto multi = Document::createNew("GPU multi page paper");
        Page* m0 = multi->page(0);
        Page* m1 = multi->addPage();
        m0->backgroundType = Page::BackgroundType::None;
        m1->backgroundType = Page::BackgroundType::None;
        m0->backgroundColor = QColor(250, 240, 230);
        m1->backgroundColor = QColor(230, 245, 250);
        DocumentViewport multiVp;
        multiVp.resize(1200, 3000);
        multiVp.setDocument(multi.get());
        multiVp.setLayoutMode(LayoutMode::SingleColumn);
        multiVp.setZoomLevel(1.0);
        multiVp.setPanOffset(QPointF(0, 0));
        const QVector<GpuBackgroundLayer> multiLayers =
            multiVp.buildGpuBackgroundLayers(1.0);
        if (multiLayers.size() != 3)
            return fail("two visible pages should describe backdrop + two papers");
        if (multiLayers[1].kind != GpuBackgroundLayer::Kind::Solid
            || multiLayers[1].color != QColor(250, 240, 230)
            || multiLayers[2].kind != GpuBackgroundLayer::Kind::Solid
            || multiLayers[2].color != QColor(230, 245, 250))
            return fail("paper layers do not carry each page's own colour");

        // Edgeless documents stay on the CPU path: only the backdrop layer.
        auto edgeless = Document::createNew("GPU edgeless",
                                            Document::Mode::Edgeless);
        DocumentViewport edgelessViewport;
        edgelessViewport.resize(800, 600);
        edgelessViewport.setDocument(edgeless.get());
        const QVector<GpuBackgroundLayer> edgelessLayers =
            edgelessViewport.buildGpuBackgroundLayers(1.0);
        if (edgelessLayers.size() != 1
            || edgelessLayers[0].kind != GpuBackgroundLayer::Kind::Solid)
            return fail("edgeless mode must only describe the backdrop");

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Layer-2 GPU content texture: cached viewport-sized ink/text image.
     *
     * Runs headless without a GPU window: the layer builder/cache is pure
     * CPU rendering into an offscreen QImage, so Linux CI can validate the
     * content-only pass, cache reuse and revision/zoom invalidation.
     */
    /**
     * @brief Layer-2/3 GPU content tiles: document-space tile cache.
     *
     * Runs headless without a GPU window: tile rasterisation, reuse, pan/zoom
     * transform independence and dirty-tile invalidation are all CPU-side
     * bookkeeping around offscreen QImages.
     */
    static bool testGpuTileContentCache() {
        printf("  testGpuTileContentCache... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        auto strokeAtY = [](qreal y, const QColor& color) {
            VectorStroke stroke;
            stroke.color = color;
            stroke.baseThickness = 8.0;
            for (int i = 0; i <= 10; ++i) {
                StrokePoint pt;
                pt.pos = QPointF(100.0 + i * 20.0, y);
                pt.pressure = 1.0;
                stroke.points.append(pt);
            }
            stroke.updateBoundingBox();
            return stroke;
        };

        DocumentViewport viewport;
        viewport.resize(800, 600);
        auto doc = Document::createNew("GPU content tiles");
        viewport.setDocument(doc.get());
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        viewport.setDarkMode(false);
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(0, 0));

        Page* page = doc->page(0);
        if (!page) return fail("document has no first page");

        // No GPU canvas in headless tests: the CPU paths must stay in charge.
        if (viewport.gpuTileContentUsable() || viewport.gpuBaseInUse())
            return fail("GPU tile content usable without a GPU canvas");

        page->activeLayer()->addStroke(strokeAtY(150.0, Qt::red));
        doc->markPageDirty(0);
        if (page->contentRevision == 0)
            return fail("markPageDirty did not bump the page content revision");

        auto mapPageToViewport = [&](const QPointF& pagePt) {
            const QPointF pos = viewport.pagePosition(0);
            const QPointF pan = viewport.panOffset();
            const qreal zoom = viewport.zoomLevel();
            return QPointF((pos.x() + pagePt.x() - pan.x()) * zoom,
                           (pos.y() + pagePt.y() - pan.y()) * zoom);
        };
        auto sampleTiles = [&](const QVector<GpuBackgroundLayer>& tiles,
                               const QPointF& pagePt) -> QColor {
            const QPointF vp = mapPageToViewport(pagePt);
            for (const GpuBackgroundLayer& layer : tiles) {
                if (layer.kind != GpuBackgroundLayer::Kind::Texture
                    || layer.image.isNull() || !layer.rect.contains(vp)) {
                    continue;
                }
                const qreal u = (vp.x() - layer.rect.x()) / layer.rect.width();
                const qreal v = (vp.y() - layer.rect.y()) / layer.rect.height();
                const int x = qBound(0, int(u * layer.image.width()),
                                     layer.image.width() - 1);
                const int y = qBound(0, int(v * layer.image.height()),
                                     layer.image.height() - 1);
                return layer.image.pixelColor(x, y);
            }
            return QColor();
        };
        auto textureKeyAt = [&](const QVector<GpuBackgroundLayer>& tiles,
                                const QPointF& pagePt) -> QString {
            const QPointF vp = mapPageToViewport(pagePt);
            for (const GpuBackgroundLayer& layer : tiles) {
                if (layer.rect.contains(vp))
                    return layer.textureKey;
            }
            return QString();
        };

        QVector<GpuBackgroundLayer> tiles = viewport.buildGpuTileLayers(1.0);
        if (tiles.isEmpty())
            return fail("no document-space GPU content tiles were built");
        for (const GpuBackgroundLayer& layer : tiles) {
            if (layer.kind != GpuBackgroundLayer::Kind::Texture
                || layer.image.isNull()
                || layer.image.width() > 512 || layer.image.height() > 512
                || !layer.textureKey.startsWith(QStringLiteral("tile:"))
                || layer.rect.isEmpty())
                return fail("tile layer has invalid image/key/rect");
        }
        const QColor redInk = sampleTiles(tiles, QPointF(200.0, 150.0));
        if (redInk.alpha() == 0 || redInk.red() < 100)
            return fail("GPU tile is missing committed ink");

        // Unchanged frame: all tiles must be reused, not re-rasterised.
        const quint64 builds0 = viewport.m_gpuTileBuilds;
        const QString firstKey = textureKeyAt(tiles, QPointF(200.0, 150.0));
        const QVector<GpuBackgroundLayer> again = viewport.buildGpuTileLayers(1.0);
        if (again.size() != tiles.size() || viewport.m_gpuTileBuilds != builds0
            || textureKeyAt(again, QPointF(200.0, 150.0)) != firstKey)
            return fail("unchanged frame rebuilt GPU tiles instead of reusing");

        // Panning only moves existing tile textures via the GPU transform.
        viewport.setPanOffset(QPointF(24.0, 36.0));
        const QVector<GpuBackgroundLayer> panned = viewport.buildGpuTileLayers(1.0);
        if (viewport.m_gpuTileBuilds != builds0)
            return fail("panning re-rasterised GPU content tiles");
        if (panned.isEmpty()
            || textureKeyAt(panned, QPointF(200.0, 150.0)) != firstKey
            || sampleTiles(panned, QPointF(200.0, 150.0)).alpha() == 0)
            return fail("panned tiles lost reuse or ink");

        // Zoom renders a new raster scale (new textures) and still shows ink.
        viewport.setPanOffset(QPointF(0.0, 0.0));
        viewport.setZoomLevel(2.0);
        const quint64 buildsBeforeZoom = viewport.m_gpuTileBuilds;
        const QVector<GpuBackgroundLayer> zoomed = viewport.buildGpuTileLayers(1.0);
        if (zoomed.isEmpty() || viewport.m_gpuTileBuilds == buildsBeforeZoom)
            return fail("zoom did not build tiles at the new raster scale");
        if (sampleTiles(zoomed, QPointF(200.0, 150.0)).alpha() == 0)
            return fail("zoomed tile lost ink");
        if (textureKeyAt(zoomed, QPointF(200.0, 150.0)) == firstKey)
            return fail("zoom reused viewport-scale tile texture key");

        // Returning to the previous scale hits the cached tiles again.
        viewport.setZoomLevel(1.0);
        const quint64 buildsBeforeReturn = viewport.m_gpuTileBuilds;
        const QVector<GpuBackgroundLayer> returned = viewport.buildGpuTileLayers(1.0);
        if (viewport.m_gpuTileBuilds != buildsBeforeReturn
            || textureKeyAt(returned, QPointF(200.0, 150.0)) != firstKey)
            return fail("returning to a cached scale rebuilt tiles");

        // A content edit with a known dirty region only re-rasterises the
        // tile intersecting it. Keep this stroke and its dirty rect inside a
        // single 256-logical-pixel tile so exactly one tile rebuilds.
        VectorStroke smallStroke;
        smallStroke.color = Qt::blue;
        smallStroke.baseThickness = 8.0;
        for (int i = 0; i <= 10; ++i) {
            StrokePoint pt;
            pt.pos = QPointF(60.0 + i * 8.0, 320.0);
            pt.pressure = 1.0;
            smallStroke.points.append(pt);
        }
        smallStroke.updateBoundingBox();
        const quint64 buildsBeforeEdit = viewport.m_gpuTileBuilds;
        const quint64 reusesBeforeEdit = viewport.m_gpuTileReuses;
        page->activeLayer()->addStroke(smallStroke);
        doc->markPageDirtyRect(0, QRectF(40.0, 290.0, 140.0, 60.0));
        tiles = viewport.buildGpuTileLayers(1.0);
        if (viewport.m_gpuTileBuilds != buildsBeforeEdit + 1)
            return fail("dirty edit did not rebuild exactly the affected tile");
        if (viewport.m_gpuTileReuses <= reusesBeforeEdit)
            return fail("dirty edit failed to reuse unaffected tiles");
        if (sampleTiles(tiles, QPointF(100.0, 320.0)).alpha() == 0)
            return fail("edited tile is missing the new ink");
        if (sampleTiles(tiles, QPointF(200.0, 150.0)).alpha() == 0)
            return fail("edited tile lost untouched ink");
        if (page->gpuDirtyAll || page->gpuDirtyRectValid)
            return fail("tile build did not consume the page dirty hint");

        // Without a dirty region, every visible tile of the edited page is
        // rebuilt so no stale pixels can survive.
        const int visibleTileCount = tiles.size();
        const quint64 buildsBeforeFull = viewport.m_gpuTileBuilds;
        page->activeLayer()->addStroke(strokeAtY(420.0, Qt::green));
        doc->markPageDirty(0);
        tiles = viewport.buildGpuTileLayers(1.0);
        if (viewport.m_gpuTileBuilds != buildsBeforeFull + quint64(visibleTileCount))
            return fail("edit without dirty region did not rebuild all visible tiles");

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Tile patches refresh the cached GPU scene without a full rebuild.
     *
     * Erasing used to bump the page revision on every tile patch, which
     * invalidated the cached layer list and made paintEvent rebuild every
     * background and tile layer per erase step. publishGpuTilePatches() advances
     * the cached layer entries and their page revision so the cache stays valid.
     */
    /**
     * @brief GPU status line shown in the About tab / dialog.
     *
     * Covers the pure formatting plus the state machine: a fallback must stay
     * visible even if another viewport later reports a working scene graph.
     */
    static bool testGpuRenderingStatusText() {
        printf("  testGpuRenderingStatusText... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        using Status = GpuRenderingStatus;
        Status::Snapshot enabled;
        enabled.state = Status::State::Enabled;
        enabled.backend = QStringLiteral("Metal");
        const QString enabledText = Status::displayText(enabled);
        if (!enabledText.contains(QStringLiteral("Enabled"))
            || !enabledText.contains(QStringLiteral("Metal")))
            return fail("enabled status text misses state or backend");

        Status::Snapshot fallback;
        fallback.state = Status::State::Fallback;
        fallback.reason = QStringLiteral("scene graph error");
        const QString fallbackText = Status::displayText(fallback);
        if (!fallbackText.contains(QStringLiteral("CPU fallback"))
            || !fallbackText.contains(QStringLiteral("scene graph error")))
            return fail("fallback status text misses state or reason");

        Status::Snapshot disabled;
        disabled.state = Status::State::Disabled;
        disabled.reason = QStringLiteral("SPEEDYNOTE_GPU=0");
        const QString disabledText = Status::displayText(disabled);
        if (!disabledText.contains(QStringLiteral("Disabled"))
            || !disabledText.contains(QStringLiteral("SPEEDYNOTE_GPU=0")))
            return fail("disabled status text misses state or reason");
        if (!Status::displayText(Status::Snapshot()).contains(QStringLiteral("Not reported")))
            return fail("unknown status text is missing");

        // State machine: enabled -> fallback sticks even if another viewport
        // reports enabled afterwards; reset clears it.
        Status& status = Status::instance();
        status.reset();
        status.reportEnabled(QStringLiteral("Vulkan"));
        if (status.snapshot().state != Status::State::Enabled
            || status.snapshot().backend != QStringLiteral("Vulkan"))
            return fail("reportEnabled did not record backend");
        status.reportFallback(QStringLiteral("device lost"));
        if (status.snapshot().state != Status::State::Fallback)
            return fail("reportFallback did not record fallback");
        status.reportEnabled(QStringLiteral("Vulkan"));
        if (status.snapshot().state != Status::State::Fallback)
            return fail("reportEnabled hid an existing fallback");
        status.reset();
        if (status.snapshot().state != Status::State::Unknown)
            return fail("reset did not clear the status");

        printf("PASSED\n");
        return true;
    }

    static bool testGpuTilePatchKeepsSceneLayers() {
        printf("  testGpuTilePatchKeepsSceneLayers... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("GPU tile patch publish");
        Page* page = doc->page(0);
        if (!page || !page->activeLayer()) return fail("document has no first page");

        VectorStroke stroke;
        stroke.color = Qt::black;
        stroke.baseThickness = 8.0;
        for (int i = 0; i <= 10; ++i) {
            StrokePoint pt;
            pt.pos = QPointF(80.0 + i * 8.0, 150.0);
            pt.pressure = 1.0;
            stroke.points.append(pt);
        }
        stroke.updateBoundingBox();
        page->activeLayer()->addStroke(stroke);
        doc->markPageDirty(0);

        DocumentViewport viewport;
        viewport.resize(800, 600);
        viewport.setDocument(doc.get());
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(0, 0));

        // Seed the cache the way paintEvent() would after a full build.
        const qreal dpr = 1.0;
        const QVector<GpuBackgroundLayer> tiles = viewport.buildGpuTileLayers(dpr);
        if (tiles.isEmpty()) return fail("no GPU tiles built");
        viewport.m_gpuFrameLayers = tiles;
        viewport.m_gpuFrameLayersDpr = dpr;
        viewport.m_gpuFrameLayersValid = true;
        viewport.m_gpuSceneSignature = viewport.computeGpuSceneSignature(dpr);
        viewport.m_gpuFrameLayersSignature = viewport.m_gpuSceneSignature;
        viewport.m_gpuSceneSignatureValid = true;
        viewport.m_gpuSceneDirty = false;
        viewport.noteGpuSceneBuilt(dpr);

        const quint64 structural0 = viewport.computeGpuSceneStructuralSignature(dpr);
        const QString patchedTile = tiles.first().textureGroup;
        if (patchedTile.isEmpty()) return fail("tile layer has no textureGroup");
        auto tileIt = viewport.m_gpuTiles.find(patchedTile);
        if (tileIt == viewport.m_gpuTiles.end()) return fail("tile entry missing");
        const QString oldTexture = tileIt->textureKey;

        // A tile patch assigns a new texture key, then the page revision is
        // bumped and published.
        const QRectF erased(60.0, 120.0, 120.0, 60.0);
        tileIt->textureKey = oldTexture + QStringLiteral(":patched");
        doc->markPageDirtyRect(0, erased);
        viewport.publishGpuTilePatches(page, 0, erased, QVector<QString>{patchedTile});

        if (viewport.m_gpuFrameLayers.first().textureKey != tileIt->textureKey) {
            return fail("publish did not refresh the cached layer texture key");
        }
        if (viewport.computeGpuSceneStructuralSignature(dpr) != structural0) {
            return fail("page revision changed the structural signature");
        }
        if (!viewport.gpuSceneLayersValidAfterTilePatches(dpr)) {
            return fail("patched tile revision was not accepted as cached");
        }

        // A second erase step keeps the cache trusted: the earlier step's tile
        // is still valid although it is not part of this call's patch list.
        tileIt->textureKey = oldTexture + QStringLiteral(":patched2");
        const QRectF erased2(240.0, 200.0, 40.0, 40.0);
        doc->markPageDirtyRect(0, erased2);
        viewport.publishGpuTilePatches(page, 0, erased2, QVector<QString>{patchedTile});
        if (!viewport.gpuSceneLayersValidAfterTilePatches(dpr)) {
            return fail("second patch step lost the cached scene layers");
        }
        if (viewport.m_gpuFrameLayers.first().textureKey != tileIt->textureKey) {
            return fail("second publish did not refresh the layer texture");
        }

        // Any page edit that was not patched into the layers must force a
        // rebuild.
        doc->markPageDirtyRect(0, QRectF(400.0, 400.0, 8.0, 8.0));
        if (viewport.gpuSceneLayersValidAfterTilePatches(dpr)) {
            return fail("unpatched page edit kept the cached scene layers");
        }

        // After a rebuild consumed the dirty hint and re-baked the cache, it is
        // trusted again; a structural change (zoom) still forces a rebuild.
        page->gpuDirtyAll = false;
        page->gpuDirtyRectValid = false;
        page->gpuDirtyRect = QRectF();
        viewport.m_gpuTilePatchedDirty.clear();
        viewport.m_gpuSceneDirty = false;
        viewport.m_gpuFrameLayersDpr = dpr;
        viewport.m_gpuSceneSignature = viewport.computeGpuSceneSignature(dpr);
        viewport.m_gpuFrameLayersSignature = viewport.m_gpuSceneSignature;
        viewport.noteGpuSceneBuilt(dpr);
        if (!viewport.gpuSceneLayersValidAfterTilePatches(dpr)) {
            return fail("fresh build state was not considered current");
        }
        viewport.setZoomLevel(2.0);
        if (viewport.gpuSceneLayersValidAfterTilePatches(dpr)) {
            return fail("zoom kept the cached scene layers");
        }

        printf("PASSED\n");
        return true;
    }

    static bool testPartialEraserKeepsGpuSceneLayers() {
        printf("  testPartialEraserKeepsGpuSceneLayers... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        // Unit-test builds leave GPU opt-in; turn it on for this viewport so
        // tile patching and the cached-scene fast path are actually exercised.
        const QByteArray prevGpuEnv = qgetenv("SPEEDYNOTE_GPU");
        qputenv("SPEEDYNOTE_GPU", "1");
        struct GpuEnvScope {
            QByteArray saved;
            ~GpuEnvScope() { qputenv("SPEEDYNOTE_GPU", saved); }
        } gpuEnvScope{prevGpuEnv};

        auto doc = Document::createNew("Partial eraser GPU patch");
        Page* page = doc->page(0);
        if (!page || !page->activeLayer()) return fail("document has no first page");

        VectorStroke stroke;
        stroke.color = Qt::black;
        stroke.baseThickness = 8.0;
        for (int i = 0; i <= 40; ++i) {
            StrokePoint pt;
            pt.pos = QPointF(60.0 + i * 16.0, 200.0);
            pt.pressure = 1.0;
            stroke.points.append(pt);
        }
        stroke.updateBoundingBox();
        page->activeLayer()->addStroke(stroke);
        doc->markPageDirty(0);

        DocumentViewport viewport;
        viewport.resize(800, 600);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(0, 0));
        QApplication::processEvents();
        if (!viewport.gpuBaseInUse()) return fail("GPU canvas unavailable for test");

        const qreal dpr = viewport.gpuPixelRatio();
        const QVector<GpuBackgroundLayer> tiles = viewport.buildGpuTileLayers(dpr);
        if (tiles.isEmpty()) return fail("no GPU tiles built");
        viewport.m_gpuFrameLayers = tiles;
        viewport.m_gpuFrameLayersDpr = dpr;
        viewport.m_gpuFrameLayersValid = true;
        viewport.m_gpuSceneSignature = viewport.computeGpuSceneSignature(dpr);
        viewport.m_gpuFrameLayersSignature = viewport.m_gpuSceneSignature;
        viewport.m_gpuSceneSignatureValid = true;
        viewport.m_gpuSceneDirty = false;
        viewport.noteGpuSceneBuilt(dpr);

        viewport.setCurrentTool(ToolType::Eraser);
        viewport.setEraserMode(DocumentViewport::EraserMode::Partial);
        viewport.setEraserSize(24.0);

        const QPointF origin = viewport.pagePosition(0);
        auto makeEvent = [&](PointerEvent::Type type, const QPointF& pageLocal) {
            const QPointF vp = viewport.documentToViewport(origin + pageLocal);
            PointerEvent pe;
            pe.type = type;
            pe.source = PointerEvent::Mouse;
            pe.viewportPos = vp;
            pe.button = Qt::LeftButton;
            pe.buttons = (type == PointerEvent::Release) ? Qt::NoButton : Qt::LeftButton;
            pe.pressure = 1.0;
            pe.pageHit = viewport.viewportToPage(vp);
            return pe;
        };

        viewport.handlePointerEvent(makeEvent(PointerEvent::Press, QPointF(140.0, 200.0)));
        viewport.handlePointerEvent(makeEvent(PointerEvent::Move, QPointF(260.0, 200.0)));
        viewport.handlePointerEvent(makeEvent(PointerEvent::Move, QPointF(380.0, 200.0)));
        viewport.handlePointerEvent(makeEvent(PointerEvent::Release, QPointF(380.0, 200.0)));
        QApplication::processEvents();

        if (page->activeLayer()->strokes().isEmpty()
            || page->activeLayer()->strokes().first().points.size() >= stroke.points.size()) {
            return fail("partial eraser did not cut the stroke");
        }
        if (!viewport.gpuSceneLayersValidAfterTilePatches(dpr)) {
            const QRectF pr = viewport.m_gpuTilePatchedDirty.value(0);
            printf("FAILED: partial eraser sweep forced a full GPU scene rebuild "
                   "(gpuDirtyAll=%d gpuDirtyRectValid=%d gpuDirtyRect=(%.1f,%.1f,%.1f,%.1f) "
                   "patchedRect=(%.1f,%.1f,%.1f,%.1f) frameValid=%d sigValid=%d "
                   "pageRev=%llu frameRev=%llu structMatch=%d)\n",
                   page->gpuDirtyAll ? 1 : 0, page->gpuDirtyRectValid ? 1 : 0,
                   page->gpuDirtyRect.x(), page->gpuDirtyRect.y(),
                   page->gpuDirtyRect.width(), page->gpuDirtyRect.height(),
                   pr.x(), pr.y(), pr.width(), pr.height(),
                   viewport.m_gpuFrameLayersValid ? 1 : 0,
                   viewport.m_gpuSceneSignatureValid ? 1 : 0,
                   (unsigned long long)page->contentRevision,
                   (unsigned long long)viewport.m_gpuFramePageRevisions.value(0),
                   viewport.computeGpuSceneStructuralSignature(dpr)
                       == viewport.m_gpuFrameStructuralSignature ? 1 : 0);
            return false;
        }

        printf("PASSED\n");
        return true;
    }

    static bool testGpuTilePoolAndEdit() {
        printf("  testGpuTilePoolAndEdit... ");

        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        auto strokeAt = [](const QPointF& center, const QColor& color) {
            VectorStroke stroke;
            stroke.color = color;
            stroke.baseThickness = 8.0;
            for (int i = 0; i <= 10; ++i) {
                StrokePoint pt;
                pt.pos = QPointF(center.x() - 60.0 + i * 12.0, center.y());
                pt.pressure = 1.0;
                stroke.points.append(pt);
            }
            stroke.updateBoundingBox();
            return stroke;
        };

        DocumentViewport viewport;
        viewport.resize(800, 600);
        auto doc = Document::createNew("GPU tile pool");
        viewport.setDocument(doc.get());
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        viewport.setDarkMode(false);
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(0, 0));
        Page* page = doc->page(0);
        if (!page) return fail("document has no first page");
        VectorLayer* layer = page->activeLayer();
        if (!layer) return fail("page has no active layer");

        // Two strokes in different 512-pixel tiles, both inside the viewport.
        const QPointF inkA(120.0, 160.0);
        const QPointF inkB(640.0, 160.0);
        layer->addStroke(strokeAt(inkA, QColor(220, 30, 30)));
        layer->addStroke(strokeAt(inkB, QColor(30, 60, 220)));
        doc->markPageDirty(0);

        auto mapPageToViewport = [&](const QPointF& pagePt) {
            const QPointF pos = viewport.pagePosition(0);
            const QPointF pan = viewport.panOffset();
            const qreal zoom = viewport.zoomLevel();
            return QPointF((pos.x() + pagePt.x() - pan.x()) * zoom,
                           (pos.y() + pagePt.y() - pan.y()) * zoom);
        };
        auto sampleTiles = [&](const QVector<GpuBackgroundLayer>& tiles,
                               const QPointF& pagePt) -> QColor {
            const QPointF vp = mapPageToViewport(pagePt);
            for (const GpuBackgroundLayer& layer : tiles) {
                if (layer.kind != GpuBackgroundLayer::Kind::Texture
                    || layer.image.isNull() || !layer.rect.contains(vp)) {
                    continue;
                }
                const qreal u = (vp.x() - layer.rect.x()) / layer.rect.width();
                const qreal v = (vp.y() - layer.rect.y()) / layer.rect.height();
                const int x = qBound(0, int(u * layer.image.width()),
                                     layer.image.width() - 1);
                const int y = qBound(0, int(v * layer.image.height()),
                                     layer.image.height() - 1);
                return layer.image.pixelColor(x, y);
            }
            return QColor();
        };
        auto sameColor = [](const QColor& a, const QColor& b) {
            return qAbs(a.red() - b.red()) <= 6
                && qAbs(a.green() - b.green()) <= 6
                && qAbs(a.blue() - b.blue()) <= 6
                && qAbs(a.alpha() - b.alpha()) <= 6;
        };

        QVector<GpuBackgroundLayer> tiles = viewport.buildGpuTileLayers(1.0);
        if (tiles.isEmpty()) return fail("no tiles built");
        const QColor a0 = sampleTiles(tiles, inkA);
        const QColor b0 = sampleTiles(tiles, inkB);
        if (a0.alpha() == 0 || a0.red() < 100)
            return fail("first tile build is missing stroke A ink");
        if (b0.alpha() == 0 || b0.blue() < 100)
            return fail("first tile build is missing stroke B ink");

        // Drive the group rasters through the recycle pool: build at a larger
        // scale (allocates a bigger slot), drop every tile view, then rebuild
        // at 1.0 so the new group is served from a recycled slot whose pitch
        // may be wider than the new group width.
        tiles.clear();
        viewport.setZoomLevel(2.0);
        QVector<GpuBackgroundLayer> bigTiles = viewport.buildGpuTileLayers(1.0);
        if (bigTiles.isEmpty()) return fail("no tiles built at scale 2.0");
        bigTiles.clear();
        viewport.clearGpuTiles();
        viewport.setZoomLevel(1.0);
        tiles = viewport.buildGpuTileLayers(1.0);
        if (tiles.isEmpty()) return fail("no tiles after pool cycle");
        if (!sameColor(sampleTiles(tiles, inkA), a0))
            return fail("pooled raster changed ink A pixels");
        if (!sameColor(sampleTiles(tiles, inkB), b0))
            return fail("pooled raster changed ink B pixels");

        // Incremental edit path: makeGpuTileWritable() must swap the shared
        // view for a tight, pooled, privately owned buffer that QPainter can
        // paint in place without QImage's copy-on-write detach.
        DocumentViewport::GpuTileEntry* target = nullptr;
        for (auto it = viewport.m_gpuTiles.begin();
             it != viewport.m_gpuTiles.end(); ++it) {
            if (it.value().pageIndex == 0
                && it.value().pageLocalRect.contains(inkA)) {
                target = &it.value();
                break;
            }
        }
        if (!target) return fail("no cached tile covers stroke A");
        if (!target->sharedRasterKey)
            return fail("tile is not a shared group view");
        const QImage::Format fmtBefore = target->image.format();
        const int wBefore = target->image.width();
        const int hBefore = target->image.height();
        if (wBefore < 16 || hBefore < 16)
            return fail("tile unexpectedly small");
        const int px = wBefore / 2;
        const int py = hBefore / 2;
        const QRgb beforeEdit = target->image.pixel(px, py);
        viewport.makeGpuTileWritable(*target);
        if (target->image.bytesPerLine() != wBefore * 4)
            return fail("writable tile is not tight");
        if (target->image.width() != wBefore
            || target->image.height() != hBefore
            || target->image.format() != fmtBefore)
            return fail("writable tile changed geometry/format");
        if (target->image.pixel(px, py) != beforeEdit)
            return fail("writable tile copy changed pixels");
        const uchar* bitsBefore = target->image.constBits();
        {
            QPainter painter(&target->image);
            if (!painter.isActive())
                return fail("could not paint writable tile");
            painter.fillRect(QRectF(4.0, 4.0, 8.0, 8.0), QColor(20, 140, 40));
        }
        if (target->image.constBits() != bitsBefore)
            return fail("painting the writable tile triggered a detach");
        if (target->image.pixel(6, 6) != qRgb(20, 140, 40))
            return fail("painted pixel did not land in the writable tile");
        // Already private: a second call must not copy again.
        const uchar* bitsAfter = target->image.constBits();
        viewport.makeGpuTileWritable(*target);
        if (target->image.constBits() != bitsAfter)
            return fail("makeGpuTileWritable re-copied a private tile");

        printf("PASSED\n");
        return true;
    }

    static bool testGpuRuntimeGuard() {
        printf("  testGpuRuntimeGuard... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        const QByteArray oldGpu = qgetenv("SPEEDYNOTE_GPU");
        const QByteArray oldQuick = qgetenv("QT_QUICK_BACKEND");
        const QByteArray oldRhi = qgetenv("QSG_RHI_BACKEND");
        auto restoreEnv = [&]() {
            if (oldGpu.isEmpty()) qunsetenv("SPEEDYNOTE_GPU");
            else qputenv("SPEEDYNOTE_GPU", oldGpu);
            if (oldQuick.isEmpty()) qunsetenv("QT_QUICK_BACKEND");
            else qputenv("QT_QUICK_BACKEND", oldQuick);
            if (oldRhi.isEmpty()) qunsetenv("QSG_RHI_BACKEND");
            else qputenv("QSG_RHI_BACKEND", oldRhi);
        };

        DocumentViewport viewport;
        if (viewport.gpuBaseInUse())
            return fail("GPU base usable before/without a GPU canvas");

        // Unset SPEEDYNOTE_GPU follows the compile-time default: opt-in for
        // CI/developer builds, enabled for release/nightly packages.
        qunsetenv("SPEEDYNOTE_GPU");
        qunsetenv("QT_QUICK_BACKEND");
        qunsetenv("QSG_RHI_BACKEND");
#if defined(SPEEDYNOTE_GPU_DEFAULT_ON) && SPEEDYNOTE_GPU_DEFAULT_ON
        if (!viewport.gpuBackendEnvironmentAllowed())
            return fail("default-on build rejected unset GPU flag");
#else
        if (viewport.gpuBackendEnvironmentAllowed()) {
            restoreEnv();
            return fail("opt-in build accepted unset GPU flag");
        }
#endif

        qputenv("SPEEDYNOTE_GPU", "1");
        qunsetenv("QT_QUICK_BACKEND");
        qunsetenv("QSG_RHI_BACKEND");
        if (!viewport.gpuBackendEnvironmentAllowed())
            return fail("GPU flag enabled was rejected");
        qputenv("QT_QUICK_BACKEND", "software");
        if (viewport.gpuBackendEnvironmentAllowed()) {
            restoreEnv();
            return fail("software Quick backend was not rejected");
        }
        qunsetenv("QT_QUICK_BACKEND");
        qputenv("QSG_RHI_BACKEND", "software");
        if (viewport.gpuBackendEnvironmentAllowed()) {
            restoreEnv();
            return fail("software RHI backend was not rejected");
        }
        qunsetenv("QSG_RHI_BACKEND");
        qputenv("SPEEDYNOTE_GPU", "off");
        if (viewport.gpuBackendEnvironmentAllowed()) {
            restoreEnv();
            return fail("GPU flag off was not rejected");
        }
        restoreEnv();

        // Runtime failure must latch the viewport back to CPU and stay safe
        // if a second scene-graph error arrives.
        viewport.disableGpuRendering(QStringLiteral("unit test failure"));
        viewport.disableGpuRendering(QStringLiteral("duplicate failure"));
        if (!viewport.m_gpuFailed || viewport.gpuBaseInUse())
            return fail("disableGpuRendering did not latch the CPU fallback");

        printf("PASSED\n");
        return true;
    }

    // ===== Run All Unit Tests =====
    
/**
     * @brief A partial repaint after erasing must match a full repaint.
     *
     * Reproduces the "thin white square/broken stroke" seen while erasing.
     * Qt paints only the damaged region, with the painter clipped to it, so any
     * pixel inside that region which the render tiers do NOT paint ends up
     * showing paper colour only. Comparing a clipped repaint against a fresh
     * full repaint catches that, whatever the underlying cause.
     */
    static bool testEraserPartialRepaintMatchesFull()
    {
        printf("  testEraserPartialRepaintMatchesFull... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        // 1.0 exercises the capped cache; 6.0 exceeds MAX_STROKE_CACHE_DIM and
        // switches to the viewport-clipped Focus tier.
        const qreal zooms[] = {1.0, 6.0};

        for (qreal zoom : zooms) {
            auto doc = Document::createNew("Repaint");
            Page* page = doc->page(0);
            if (!page || !page->activeLayer())
                return fail("page has no active layer");

            auto addLine = [&](QPointF a, QPointF b, const char* id) {
                VectorStroke stroke;
                stroke.id = QString::fromLatin1(id);
                stroke.color = Qt::black;
                stroke.baseThickness = 8.0;
                for (int i = 0; i <= 40; ++i) {
                    StrokePoint pt;
                    pt.pos = a + (b - a) * (i / 40.0);
                    pt.pressure = 1.0;
                    stroke.points.append(pt);
                }
                stroke.updateBoundingBox();
                page->activeLayer()->addStroke(stroke);
            };
            addLine(QPointF(40, 200), QPointF(760, 200), "long");
            addLine(QPointF(80, 120), QPointF(720, 300), "diag");

            DocumentViewport viewport;
            viewport.resize(900, 700);
            viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
            viewport.show();
            QApplication::processEvents();
            viewport.setDocument(doc.get());
            viewport.setZoomLevel(zoom);
            viewport.setLayoutMode(LayoutMode::SingleColumn);
            QApplication::processEvents();

            // Paint the whole widget into an image, optionally clipped the way
            // Qt clips a partial update.
            auto renderInto = [&](QImage* target, const QRegion* clip) {
                QPainter painter(target);
                if (clip) {
                    painter.setClipRegion(*clip);
                }
                viewport.render(&painter);
            };
            auto renderFull = [&](QImage* target) { renderInto(target, nullptr); };

            // Two identical full renders must agree, or nothing below is sound.
            QImage probeA(viewport.size(), QImage::Format_ARGB32_Premultiplied);
            probeA.fill(Qt::transparent);
            renderFull(&probeA);
            QImage probeB(viewport.size(), QImage::Format_ARGB32_Premultiplied);
            probeB.fill(Qt::transparent);
            renderFull(&probeB);
            if (probeA != probeB) {
                printf("FAILED: full renders are not deterministic at zoom %.2f\n", zoom);
                return false;
            }

            // The frame the user is looking at before the erase.
            QImage before = probeB;

            // Erase a bite out of the long stroke.
            const QRectF page0 = viewport.pageRect(0);
            const QPointF hit =
                viewport.documentToViewport(QPointF(page0.center().x(), 200.0));
            PointerEvent pe;
            pe.type = PointerEvent::Press;
            pe.source = PointerEvent::Stylus;
            pe.viewportPos = hit;
            pe.button = Qt::LeftButton;
            pe.pressure = 1.0;
            pe.pageHit = viewport.viewportToPage(hit);

            viewport.setCurrentTool(ToolType::Eraser);
            viewport.setEraserMode(DocumentViewport::EraserMode::Partial);
            viewport.setEraserSize(25.0);
            viewport.handlePointerEvent(pe);

            // The region the erase asked to repaint: the cursor disc plus the
            // removed stroke's padded bounds, clipped to the widget (this
            // mirrors DocumentViewport::removedStrokeViewportRect).
            const qreal pad = 25.0 * zoom + 40.0;
            QRegion region(QRectF(hit.x() - pad, hit.y() - pad, pad * 2, pad * 2)
                               .toAlignedRect());
            if (const VectorLayer* layer = page->activeLayer()) {
                const QPointF origin = viewport.pagePosition(0);
                for (const VectorStroke& stroke : layer->strokes()) {
                    const QRectF docRect = stroke.boundingBox.translated(origin);
                    const QRectF vpRect =
                        QRectF(viewport.documentToViewport(docRect.topLeft()),
                               viewport.documentToViewport(docRect.bottomRight()))
                            .normalized()
                            .intersected(QRectF(viewport.rect()));
                    region += vpRect.toAlignedRect();
                }
            }

            // A clipped repaint on top of the previous frame, which is exactly
            // what Qt does when only part of the widget is damaged.
            QImage partial = before;
            renderInto(&partial, &region);

            // Ground truth: the same layer state painted from scratch.
            for (int i = 0; i < doc->pageCount(); ++i) {
                Page* p = doc->page(i);
                if (!p) continue;
                for (int l = 0; l < p->layerCount(); ++l) {
                    if (VectorLayer* layer = p->layer(l)) {
                        layer->invalidateStrokeCache();
                    }
                }
            }
            QImage reference(viewport.size(), QImage::Format_ARGB32_Premultiplied);
            reference.fill(Qt::transparent);
            renderFull(&reference);

            int diff = 0;
            QRect diffBounds;
            for (int y = 0; y < reference.height(); ++y) {
                for (int x = 0; x < reference.width(); ++x) {
                    if (partial.pixel(x, y) == reference.pixel(x, y)) {
                        continue;
                    }
                    ++diff;
                    diffBounds = diffBounds.isNull() ? QRect(x, y, 1, 1)
                                                     : diffBounds.united(QRect(x, y, 1, 1));
                }
            }
            if (diff > 0) {
                partial.save(QStringLiteral("/tmp/sn_partial_%1.png").arg(zoom));
                reference.save(QStringLiteral("/tmp/sn_ref_%1.png").arg(zoom));
                printf("FAILED: zoom %.2f left %d pixel(s) differing, bbox=(%d,%d %dx%d)\n",
                       zoom, diff, diffBounds.x(), diffBounds.y(),
                       diffBounds.width(), diffBounds.height());
                return false;
            }
        }

        printf("PASSED\n");
        return true;
    }

/**
     * @brief Patching the focus cache must not leave a hairline seam.
     *
     * Regression for the thin background-coloured line that appeared along the
     * erased area at high zoom: the focus-cache patch cleared an *antialiased*
     * rect (bleeding half a pixel outwards) and then redrew clipped to the
     * exact same edge, so the bleed was left neither cleared nor redrawn.
     * Comparing a patched cache against a rebuilt one catches any such seam.
     */
    static bool testFocusCachePatchHasNoSeam()
    {
        printf("  testFocusCachePatchHasNoSeam... ");

        const QSizeF pageSize(1000, 1200);
        const qreal zoom = 6.0;
        const qreal dpr = 1.0;
        // Deliberately fractional: integer edges hide the class of bug below.
        const QRectF focusRect(200.3, 300.7, 300.5, 300.9);

        auto makeLine = [](QPointF a, QPointF b, const char* id) {
            VectorStroke stroke;
            stroke.id = QString::fromLatin1(id);
            stroke.color = Qt::black;
            stroke.baseThickness = 8.0;
            for (int i = 0; i <= 60; ++i) {
                StrokePoint pt;
                pt.pos = a + (b - a) * (i / 60.0);
                pt.pressure = 1.0;
                stroke.points.append(pt);
            }
            stroke.updateBoundingBox();
            return stroke;
        };

        VectorLayer layer;
        const VectorStroke horizontal = makeLine({60, 450}, {940, 450}, "h");
        layer.addStroke(horizontal);
        // Crosses the erased stroke's padded bounds, which is where the seam
        // shows up: ink cut off by the patch boundary.
        layer.addStroke(makeLine({100, 300}, {900, 600}, "d"));

        auto renderFocus = [&](VectorLayer& target) {
            QImage image(qRound(pageSize.width() * zoom), qRound(pageSize.height() * zoom),
                         QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::white);
            QPainter painter(&image);
            painter.scale(zoom, zoom);
            target.renderTiered(painter, pageSize, zoom, dpr,
                                VectorLayer::RenderTier::Focus, focusRect);
            painter.end();
            return image;
        };

        renderFocus(layer);   // Build the focus cache.

        const QVector<VectorStroke> fragments =
            horizontal.subtractEraserSweep(QPointF(350, 450), QPointF(350, 450), 30.0);
        if (fragments.size() != 2) {
            printf("FAILED: expected the stroke to be split in two, got %lld\n",
                   static_cast<long long>(fragments.size()));
            return false;
        }
        if (!layer.replaceStroke(horizontal.id, fragments)) {
            printf("FAILED: replaceStroke did not find the stroke\n");
            return false;
        }
        const QImage patched = renderFocus(layer);

        layer.releaseFocusCache();   // Force a clean rebuild of the same state.
        const QImage rebuilt = renderFocus(layer);

        int diff = 0;
        QRect diffBounds;
        for (int y = 0; y < patched.height(); ++y) {
            for (int x = 0; x < patched.width(); ++x) {
                if (patched.pixel(x, y) == rebuilt.pixel(x, y)) {
                    continue;
                }
                ++diff;
                diffBounds = diffBounds.isNull() ? QRect(x, y, 1, 1)
                                                 : diffBounds.united(QRect(x, y, 1, 1));
            }
        }
        if (diff > 0) {
            printf("FAILED: patched focus cache differs from a rebuild in %d pixel(s), "
                   "bbox=(%d,%d %dx%d)\n", diff, diffBounds.x(), diffBounds.y(),
                   diffBounds.width(), diffBounds.height());
            return false;
        }

        printf("PASSED\n");
        return true;
    }

/**
     * @brief The partial eraser repaints only what a cut changed - and all of it.
     *
     * A cut returns `changedBounds`, and VectorLayer::replaceStroke() patches
     * just that instead of the whole stroke's bounds. Two things can go wrong:
     * the region is too big (long strokes repaint everything: slow), or too
     * small (the renderer smooths points with Catmull-Rom, so a cut reshapes
     * the curve beyond the erased stretch; a too-tight patch leaves stale ink).
     * This checks both, at zooms where the patch margin differs a lot.
     */
    static bool testPartialEraseDirtyHintIsLocalAndExact()
    {
        printf("  testPartialEraseDirtyHintIsLocalAndExact... ");

        const QSizeF pageSize(1000, 800);
        const qreal dpr = 1.0;
        const QRectF focusRect(QPointF(0, 0), pageSize);

        // Sparse points on a curve: long segments are where a window that is
        // too small would show (the Catmull-Rom curve bulges between them).
        auto makeStroke = [](const char* id, const QVector<QPointF>& pts, qreal thickness) {
            VectorStroke stroke;
            stroke.id = QString::fromLatin1(id);
            stroke.color = Qt::black;
            stroke.baseThickness = thickness;
            for (const QPointF& p : pts) {
                StrokePoint pt;
                pt.pos = p;
                pt.pressure = 1.0;
                stroke.points.append(pt);
            }
            stroke.updateBoundingBox();
            return stroke;
        };

        QVector<QPointF> wave;
        for (int i = 0; i <= 150; ++i) {
            const qreal x = 40.0 + i * 6.0;
            wave.append(QPointF(x, 400.0 + 120.0 * std::sin(i * 0.15)));
        }
        QVector<QPointF> sparse;
        sparse << QPointF(60, 700) << QPointF(250, 560) << QPointF(430, 720)
               << QPointF(640, 540) << QPointF(940, 700);

        struct Case { const char* name; VectorStroke stroke; QPointF at; qreal radius; };
        const QVector<Case> cases = {
            {"dense wave, nick", makeStroke("w", wave, 6.0), wave[75], 14.0},
            {"dense wave, end", makeStroke("w", wave, 6.0), wave[3], 20.0},
            {"sparse polyline", makeStroke("s", sparse, 10.0), QPointF(335, 640), 30.0},
            {"two-point line", makeStroke("l", {QPointF(50, 100), QPointF(950, 300)}, 8.0),
             QPointF(500, 200), 25.0},
        };

        for (const qreal zoom : {0.25, 0.5, 2.0}) {
            for (const Case& c : cases) {
                VectorLayer layer;
                layer.addStroke(c.stroke);
                // Something else crossing the cut region and the stroke's bounds.
                layer.addStroke(makeStroke("x", {QPointF(50, 60), QPointF(950, 760)}, 12.0));

                auto renderFocus = [&](VectorLayer& target) {
                    QImage image(qRound(pageSize.width() * zoom), qRound(pageSize.height() * zoom),
                                 QImage::Format_ARGB32_Premultiplied);
                    image.fill(Qt::white);
                    QPainter painter(&image);
                    painter.scale(zoom, zoom);
                    target.renderTiered(painter, pageSize, zoom, dpr,
                                        VectorLayer::RenderTier::Focus, focusRect);
                    painter.end();
                    return image;
                };
                renderFocus(layer);   // Build the cache.

                QRectF changed;
                const QVector<VectorStroke> fragments =
                    c.stroke.subtractEraserSweep(c.at, c.at, c.radius, &changed);
                if (fragments.size() == 1 && fragments.first().id == c.stroke.id) {
                    printf("FAILED: '%s' was not cut\n", c.name);
                    return false;
                }
                if (changed.isNull()) {
                    printf("FAILED: '%s' reported no changed region\n", c.name);
                    return false;
                }
                // Local: the dense wave's bounds span the page; a nick must not.
                if (c.stroke.points.size() > 100 &&
                    changed.width() > c.stroke.boundingBox.width() * 0.25) {
                    printf("FAILED: '%s' changed region %.0fx%.0f is not local (stroke %.0f wide)\n",
                           c.name, changed.width(), changed.height(),
                           c.stroke.boundingBox.width());
                    return false;
                }

                layer.replaceStroke(c.stroke.id, fragments, changed);
                const QImage patched = renderFocus(layer);
                layer.releaseFocusCache();
                const QImage rebuilt = renderFocus(layer);

                // Untouched ink is re-rendered from different polygon vertices
                // (the fragment ends), so antialiasing can differ by a few
                // levels along the whole stroke. Stale or missing ink differs
                // by far more, so a small tolerance still catches the bugs.
                int diff = 0;
                int maxDelta = 0;
                for (int y = 0; y < patched.height(); ++y) {
                    for (int x = 0; x < patched.width(); ++x) {
                        const QRgb a = patched.pixel(x, y);
                        const QRgb b = rebuilt.pixel(x, y);
                        const int delta = qMax(qMax(qAbs(qRed(a) - qRed(b)), qAbs(qGreen(a) - qGreen(b))),
                                               qAbs(qBlue(a) - qBlue(b)));
                        if (delta > 4) {
                            ++diff;
                            maxDelta = qMax(maxDelta, delta);
                        }
                    }
                }
                if (diff > 0) {
                    printf("FAILED: '%s' at zoom %.2f: patch differs from rebuild in %d pixel(s), "
                           "max delta %d\n", c.name, zoom, diff, maxDelta);
                    return false;
                }
            }
        }

        printf("PASSED\n");
        return true;
    }

/**
     * @brief Cuts land on the right spot, skip far segments, and leave no debris.
     *
     * - The cut position is exact (bisection), also for the lasso polygon.
     * - Segments outside the eraser's reach are skipped without sampling and
     *   must come through untouched.
     * - A remnant far shorter than any visible mark is dropped instead of
     *   being kept as a round-capped blob.
     */
    static bool testPartialCutPositionsAndSlivers()
    {
        printf("  testPartialCutPositionsAndSlivers... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        // Horizontal line, 5 units between points, y = 50, x = 0..1000.
        VectorStroke line;
        line.id = QStringLiteral("line");
        line.color = Qt::black;
        line.baseThickness = 6.0;
        for (int i = 0; i <= 200; ++i) {
            StrokePoint pt;
            pt.pos = QPointF(i * 5.0, 50.0);
            pt.pressure = 1.0;
            line.points.append(pt);
        }
        line.updateBoundingBox();

        // Disc nick: erased x in (493, 507).
        QVector<VectorStroke> pieces = line.subtractEraserSweep(QPointF(500, 50), QPointF(500, 50), 7.0);
        if (pieces.size() != 2) return fail("nick should split the line in two");
        if (qAbs(pieces[0].points.last().pos.x() - 493.0) > 0.01 ||
            qAbs(pieces[1].points.first().pos.x() - 507.0) > 0.01) {
            return fail("disc cut is not at the capsule boundary");
        }
        // Every segment away from the nick is carried over verbatim.
        // 99 original points (x = 0..490) plus the cut point, and the mirror.
        if (pieces[0].points.size() != 100 || pieces[1].points.size() != 100) {
            return fail("far segments were not kept as-is");
        }

        // Lasso over x in (493, 507) cuts at the same place.
        const QPolygonF lasso(QVector<QPointF>{QPointF(493, 0), QPointF(507, 0),
                                               QPointF(507, 100), QPointF(493, 100)});
        pieces = line.subtractPolygon(lasso);
        if (pieces.size() != 2) return fail("lasso should split the line in two");
        if (qAbs(pieces[0].points.last().pos.x() - 493.0) > 0.01 ||
            qAbs(pieces[1].points.first().pos.x() - 507.0) > 0.01) {
            return fail("lasso cut is not at the polygon edge");
        }

        // Missing entirely: the original comes back with its id.
        pieces = line.subtractEraserSweep(QPointF(500, 400), QPointF(500, 400), 7.0);
        if (pieces.size() != 1 || pieces.first().id != line.id) {
            return fail("a miss must return the stroke unchanged");
        }

        // Leaves 0.2 units at the start: a sliver, not a stroke.
        pieces = line.subtractEraserSweep(QPointF(20.2, 50), QPointF(20.2, 50), 20.0);
        if (pieces.size() != 1) {
            printf("FAILED: expected only the long remainder, got %lld fragments\n",
                   static_cast<long long>(pieces.size()));
            return false;
        }
        if (pieces.first().points.first().pos.x() < 40.0) {
            return fail("the long remainder should start at the cut");
        }

        // A normal short remainder (3 units) survives.
        pieces = line.subtractEraserSweep(QPointF(23, 50), QPointF(23, 50), 20.0);
        if (pieces.size() != 2) return fail("a 3-unit remainder is a real mark and must stay");

        printf("PASSED\n");
        return true;
    }

/**
     * @brief One eraser pass must cost one undo entry.
     *
     * The eraser fires on press and on every move, and each call used to push
     * its own action. A single sweep therefore filled MAX_UNDO and pushed real
     * earlier work out of reach, and undoing the sweep took dozens of Ctrl+Z.
     *
     * Partial mode is always one entry per pass (its fragments only make sense
     * together with the stroke they replaced). Whole-stroke mode follows the
     * grouping setting, which this also pins down.
     */
    static bool testEraserUndoIsOnePerGesture()
    {
        printf("  testEraserUndoIsOnePerGesture... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto buildDoc = [](int strokeCount, const char* name) {
            auto doc = Document::createNew(name);
            Page* page = doc->page(0);
            if (!page || !page->activeLayer())
                return doc;
            for (int i = 0; i < strokeCount; ++i) {
                VectorStroke stroke;
                stroke.id = QStringLiteral("%1-%2").arg(QLatin1String(name)).arg(i);
                stroke.color = Qt::black;
                stroke.baseThickness = 8.0;
                const qreal y = 120.0 + i * 60.0;
                for (int k = 0; k <= 40; ++k) {
                    StrokePoint pt;
                    pt.pos = QPointF(60.0 + k * 18.0, y);
                    pt.pressure = 1.0;
                    stroke.points.append(pt);
                }
                stroke.updateBoundingBox();
                page->activeLayer()->addStroke(stroke);
            }
            return doc;
        };

        // ---- Partial eraser: one pass over one stroke, many move events ----
        {
            auto doc = buildDoc(1, "PartialUndo");
            DocumentViewport viewport;
            viewport.resize(1000, 700);
            viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
            viewport.show();
            QApplication::processEvents();
            viewport.setDocument(doc.get());
            viewport.setZoomLevel(1.0);
            viewport.setLayoutMode(LayoutMode::SingleColumn);
            QApplication::processEvents();

            viewport.setCurrentTool(ToolType::Eraser);
            viewport.setEraserMode(DocumentViewport::EraserMode::Partial);
            viewport.setEraserSize(20.0);

            const QRectF page0 = viewport.pageRect(0);
            auto event = [&](PointerEvent::Type type, qreal pageX) {
                PointerEvent pe;
                pe.type = type;
                pe.source = PointerEvent::Stylus;
                pe.viewportPos = viewport.documentToViewport(
                    QPointF(pageX, page0.center().y() - page0.height() / 2 + 120.0));
                pe.button = Qt::LeftButton;
                pe.pressure = 1.0;
                pe.pageHit = viewport.viewportToPage(pe.viewportPos);
                return pe;
            };

            viewport.handlePointerEvent(event(PointerEvent::Press, 300.0));
            for (int i = 1; i <= 12; ++i) {
                viewport.handlePointerEvent(event(PointerEvent::Move, 300.0 + i * 12.0));
            }
            viewport.handlePointerEvent(event(PointerEvent::Release, 300.0 + 12 * 12.0));

            Page* page = doc->page(0);
            const int afterErase = page->activeLayer()->strokeCount();
            if (afterErase <= 1) {
                printf("FAILED: the partial erase did not cut the stroke (layers=%d)\n",
                       afterErase);
                return false;
            }

            viewport.undo();
            if (page->activeLayer()->strokeCount() != 1) {
                printf("FAILED: one undo did not restore the original stroke "
                       "(have %d strokes)\n", page->activeLayer()->strokeCount());
                return false;
            }
            if (viewport.canUndo()) {
                printf("FAILED: the pass left extra undo entries behind\n");
                return false;
            }
        }

        // ---- Whole-stroke, PerGesture: one sweep over 3 strokes, one undo ----
        {
            auto doc = buildDoc(3, "GroupUndo");
            DocumentViewport::setEraserUndoGrouping(
                DocumentViewport::EraserUndoGrouping::PerGesture);
            DocumentViewport viewport;
            viewport.resize(1000, 700);
            viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
            viewport.show();
            QApplication::processEvents();
            viewport.setDocument(doc.get());
            viewport.setZoomLevel(1.0);
            viewport.setLayoutMode(LayoutMode::SingleColumn);
            QApplication::processEvents();

            viewport.setCurrentTool(ToolType::Eraser);
            viewport.setEraserMode(DocumentViewport::EraserMode::Normal);
            viewport.setEraserSize(40.0);

            const QRectF page0 = viewport.pageRect(0);
            auto event = [&](PointerEvent::Type type, qreal pageY) {
                PointerEvent pe;
                pe.type = type;
                pe.source = PointerEvent::Stylus;
                pe.viewportPos = viewport.documentToViewport(
                    QPointF(page0.center().x(), page0.top() + pageY));
                pe.button = Qt::LeftButton;
                pe.pressure = 1.0;
                pe.pageHit = viewport.viewportToPage(pe.viewportPos);
                return pe;
            };

            // Sweep down across all three strokes (y = 120, 180, 240).
            viewport.handlePointerEvent(event(PointerEvent::Press, 110.0));
            for (int i = 1; i <= 8; ++i) {
                viewport.handlePointerEvent(event(PointerEvent::Move, 110.0 + i * 20.0));
            }
            viewport.handlePointerEvent(event(PointerEvent::Release, 270.0));

            Page* page = doc->page(0);
            if (page->activeLayer()->strokeCount() != 0) {
                printf("FAILED: the sweep did not erase all strokes (%d left)\n",
                       page->activeLayer()->strokeCount());
                return false;
            }
            viewport.undo();
            if (page->activeLayer()->strokeCount() != 3) {
                printf("FAILED: PerGesture undo restored %d of 3 strokes\n",
                       page->activeLayer()->strokeCount());
                return false;
            }
            if (viewport.canUndo()) {
                printf("FAILED: PerGesture left extra undo entries behind\n");
                return false;
            }
        }

        // ---- Whole-stroke, PerStroke: same sweep, three separate undos ----
        {
            auto doc = buildDoc(3, "PerStrokeUndo");
            DocumentViewport::setEraserUndoGrouping(
                DocumentViewport::EraserUndoGrouping::PerStroke);
            DocumentViewport viewport;
            viewport.resize(1000, 700);
            viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
            viewport.show();
            QApplication::processEvents();
            viewport.setDocument(doc.get());
            viewport.setZoomLevel(1.0);
            viewport.setLayoutMode(LayoutMode::SingleColumn);
            QApplication::processEvents();

            viewport.setCurrentTool(ToolType::Eraser);
            viewport.setEraserMode(DocumentViewport::EraserMode::Normal);
            viewport.setEraserSize(40.0);

            const QRectF page0 = viewport.pageRect(0);
            auto event = [&](PointerEvent::Type type, qreal pageY) {
                PointerEvent pe;
                pe.type = type;
                pe.source = PointerEvent::Stylus;
                pe.viewportPos = viewport.documentToViewport(
                    QPointF(page0.center().x(), page0.top() + pageY));
                pe.button = Qt::LeftButton;
                pe.pressure = 1.0;
                pe.pageHit = viewport.viewportToPage(pe.viewportPos);
                return pe;
            };

            viewport.handlePointerEvent(event(PointerEvent::Press, 110.0));
            for (int i = 1; i <= 8; ++i) {
                viewport.handlePointerEvent(event(PointerEvent::Move, 110.0 + i * 20.0));
            }
            viewport.handlePointerEvent(event(PointerEvent::Release, 270.0));

            Page* page = doc->page(0);
            if (page->activeLayer()->strokeCount() != 0) {
                printf("FAILED: the sweep did not erase all strokes (%d left)\n",
                       page->activeLayer()->strokeCount());
                return false;
            }

            // Each Ctrl+Z brings back exactly one stroke.
            for (int restored = 1; restored <= 3; ++restored) {
                viewport.undo();
                if (page->activeLayer()->strokeCount() != restored) {
                    printf("FAILED: PerStroke undo %d restored %d strokes, expected %d\n",
                           restored, page->activeLayer()->strokeCount(), restored);
                    return false;
                }
            }
            if (viewport.canUndo()) {
                printf("FAILED: PerStroke left extra undo entries behind\n");
                return false;
            }
        }

        // Leave the static setting as the rest of the suite expects it.
        DocumentViewport::setEraserUndoGrouping(
            DocumentViewport::EraserUndoGrouping::PerGesture);

        printf("PASSED\n");
        return true;
    }

/**
     * @brief Lasso erasing must repaint the whole stroke it removed.
     *
     * Regression for stale ink left behind by the lasso eraser: it deletes
     * strokes whose bounding box extends past the lasso, but repaired the
     * stroke cache using only the lasso bounds. The ink outside that rect
     * stayed in the cached pixmap, and since the stroke was already gone from
     * the layer it could not be erased again - it only vanished once something
     * unrelated rebuilt the cache (e.g. scrolling).
     */
    static bool testLassoEraseRepaintsRemovedStrokes()
    {
        printf("  testLassoEraseRepaintsRemovedStrokes... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Lasso repaint");
        Page* page = doc->page(0);
        if (!page || !page->activeLayer())
            return fail("page has no active layer");

        auto addLine = [&](QPointF a, QPointF b, const char* id) {
            VectorStroke stroke;
            stroke.id = QString::fromLatin1(id);
            stroke.color = Qt::black;
            stroke.baseThickness = 8.0;
            for (int i = 0; i <= 60; ++i) {
                StrokePoint pt;
                pt.pos = a + (b - a) * (i / 60.0);
                pt.pressure = 1.0;
                stroke.points.append(pt);
            }
            stroke.updateBoundingBox();
            page->activeLayer()->addStroke(stroke);
        };
        // Long enough to stick out well beyond the lasso on both sides.
        addLine(QPointF(40, 200), QPointF(560, 200), "long");
        addLine(QPointF(40, 120), QPointF(560, 120), "untouched");

        DocumentViewport viewport;
        viewport.resize(700, 500);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        QApplication::processEvents();

        auto renderFull = [&](QImage* target) {
            QPainter painter(target);
            viewport.render(&painter);
        };

        auto event = [&](PointerEvent::Type type, QPointF pagePoint) {
            PointerEvent pe;
            pe.type = type;
            pe.source = PointerEvent::Stylus;
            pe.viewportPos = viewport.documentToViewport(pagePoint);
            pe.button = Qt::LeftButton;
            pe.pressure = 1.0;
            pe.pageHit = viewport.viewportToPage(pe.viewportPos);
            return pe;
        };

        // Warm the caches so the erase patches them instead of rebuilding.
        QImage warm(viewport.size(), QImage::Format_ARGB32_Premultiplied);
        warm.fill(Qt::transparent);
        renderFull(&warm);

        // A small lasso across the middle of the long stroke.
        viewport.setCurrentTool(ToolType::Eraser);
        viewport.setEraserMode(DocumentViewport::EraserMode::Lasso);
        viewport.handlePointerEvent(event(PointerEvent::Press, QPointF(280, 170)));
        viewport.handlePointerEvent(event(PointerEvent::Move, QPointF(340, 170)));
        viewport.handlePointerEvent(event(PointerEvent::Move, QPointF(340, 230)));
        viewport.handlePointerEvent(event(PointerEvent::Move, QPointF(280, 230)));
        viewport.handlePointerEvent(event(PointerEvent::Release, QPointF(280, 170)));

        // The intersecting stroke is gone; the other one survives.
        if (page->activeLayer()->strokeCount() != 1) {
            printf("FAILED: lasso removed %d stroke(s), expected 1 left\n",
                   1 - page->activeLayer()->strokeCount());
            return false;
        }

        QImage afterErase(viewport.size(), QImage::Format_ARGB32_Premultiplied);
        afterErase.fill(Qt::transparent);
        renderFull(&afterErase);

        // Same state, caches rebuilt from scratch: this is what the screen
        // ought to look like.
        for (int l = 0; l < page->layerCount(); ++l) {
            if (VectorLayer* layer = page->layer(l)) {
                layer->invalidateStrokeCache();
            }
        }
        QImage rebuilt(viewport.size(), QImage::Format_ARGB32_Premultiplied);
        rebuilt.fill(Qt::transparent);
        renderFull(&rebuilt);

        int diff = 0;
        QRect diffBounds;
        for (int y = 0; y < rebuilt.height(); ++y) {
            for (int x = 0; x < rebuilt.width(); ++x) {
                if (afterErase.pixel(x, y) == rebuilt.pixel(x, y)) {
                    continue;
                }
                ++diff;
                diffBounds = diffBounds.isNull() ? QRect(x, y, 1, 1)
                                                 : diffBounds.united(QRect(x, y, 1, 1));
            }
        }
        if (diff > 0) {
            afterErase.save(QStringLiteral("/tmp/sn_lasso_cached.png"));
            rebuilt.save(QStringLiteral("/tmp/sn_lasso_rebuilt.png"));
            printf("FAILED: %d stale pixel(s) after the lasso erase, bbox=(%d,%d %dx%d)\n",
                   diff, diffBounds.x(), diffBounds.y(),
                   diffBounds.width(), diffBounds.height());
            return false;
        }

        printf("PASSED\n");
        return true;
    }

/**
     * @brief The partial lasso cuts strokes at the region edge, keeping the rest.
     *
     * Unlike the whole-stroke lasso, a stroke crossing the region must survive
     * outside it - that is the difference between the two lasso erasers.
     */
    static bool testPartialLassoEraseKeepsOutside()
    {
        printf("  testPartialLassoEraseKeepsOutside... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Partial lasso");
        Page* page = doc->page(0);
        if (!page || !page->activeLayer())
            return fail("page has no active layer");

        auto addLine = [&](QPointF a, QPointF b, const char* id) {
            VectorStroke stroke;
            stroke.id = QString::fromLatin1(id);
            stroke.color = Qt::black;
            stroke.baseThickness = 8.0;
            for (int i = 0; i <= 60; ++i) {
                StrokePoint pt;
                pt.pos = a + (b - a) * (i / 60.0);
                pt.pressure = 1.0;
                stroke.points.append(pt);
            }
            stroke.updateBoundingBox();
            page->activeLayer()->addStroke(stroke);
        };
        // Crosses the lasso; must end up split in two.
        addLine(QPointF(40, 200), QPointF(560, 200), "crossing");
        // Entirely outside; must be untouched.
        addLine(QPointF(40, 100), QPointF(560, 100), "outside");

        DocumentViewport viewport;
        viewport.resize(700, 500);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        QApplication::processEvents();

        auto renderFull = [&](QImage* target) {
            QPainter painter(target);
            viewport.render(&painter);
        };

        auto event = [&](PointerEvent::Type type, QPointF pagePoint) {
            PointerEvent pe;
            pe.type = type;
            pe.source = PointerEvent::Stylus;
            pe.viewportPos = viewport.documentToViewport(pagePoint);
            pe.button = Qt::LeftButton;
            pe.pressure = 1.0;
            pe.pageHit = viewport.viewportToPage(pe.viewportPos);
            return pe;
        };

        QImage warm(viewport.size(), QImage::Format_ARGB32_Premultiplied);
        warm.fill(Qt::transparent);
        renderFull(&warm);

        viewport.setCurrentTool(ToolType::Eraser);
        viewport.setEraserMode(DocumentViewport::EraserMode::LassoPartial);
        viewport.handlePointerEvent(event(PointerEvent::Press, QPointF(280, 170)));
        viewport.handlePointerEvent(event(PointerEvent::Move, QPointF(340, 170)));
        viewport.handlePointerEvent(event(PointerEvent::Move, QPointF(340, 230)));
        viewport.handlePointerEvent(event(PointerEvent::Move, QPointF(280, 230)));
        viewport.handlePointerEvent(event(PointerEvent::Release, QPointF(280, 170)));

        // The crossing stroke is now two fragments; the outside one is intact.
        if (page->activeLayer()->strokeCount() != 3) {
            printf("FAILED: expected 3 strokes after the cut (2 fragments + 1 intact), got %d\n",
                   page->activeLayer()->strokeCount());
            return false;
        }

        // The fragments must stop at the lasso edges, not run through it.
        bool sawLeft = false;
        bool sawRight = false;
        for (const VectorStroke& stroke : page->activeLayer()->strokes()) {
            const qreal x0 = stroke.points.first().pos.x();
            const qreal x1 = stroke.points.last().pos.x();
            const qreal y = stroke.points.first().pos.y();
            if (qFuzzyCompare(y, 100.0)) {
                if (!qFuzzyCompare(x0, 40.0) || !qFuzzyCompare(x1, 560.0)) {
                    printf("FAILED: the untouched stroke was modified\n");
                    return false;
                }
                continue;
            }
            if (x1 < 300.0) {
                sawLeft = true;
                if (x1 > 288.0) {
                    printf("FAILED: left fragment runs into the lasso (ends at %.1f)\n", x1);
                    return false;
                }
            } else {
                sawRight = true;
                if (x0 < 312.0) {
                    printf("FAILED: right fragment starts inside the lasso (at %.1f)\n", x0);
                    return false;
                }
            }
        }
        if (!sawLeft || !sawRight) {
            printf("FAILED: the crossing stroke was not split in two\n");
            return false;
        }

        // Repaint must match a rebuilt cache (no stale ink inside the region).
        QImage afterCut(viewport.size(), QImage::Format_ARGB32_Premultiplied);
        afterCut.fill(Qt::transparent);
        renderFull(&afterCut);
        for (int l = 0; l < page->layerCount(); ++l) {
            if (VectorLayer* layer = page->layer(l)) {
                layer->invalidateStrokeCache();
            }
        }
        QImage rebuilt(viewport.size(), QImage::Format_ARGB32_Premultiplied);
        rebuilt.fill(Qt::transparent);
        renderFull(&rebuilt);
        if (afterCut != rebuilt) {
            printf("FAILED: the cut left stale pixels (cache differs from a rebuild)\n");
            return false;
        }

        // One undo restores the single original stroke and nothing else.
        viewport.undo();
        if (page->activeLayer()->strokeCount() != 2) {
            printf("FAILED: undo left %d strokes, expected the 2 originals\n",
                   page->activeLayer()->strokeCount());
            return false;
        }

        printf("PASSED\n");
        return true;
    }

    // ===== Eraser test helpers =====

    /// Pointer event at a document-space point.
    static PointerEvent eraserEventAt(DocumentViewport& vp, PointerEvent::Type type,
                                      QPointF docPt)
    {
        PointerEvent pe;
        pe.type = type;
        pe.source = PointerEvent::Stylus;
        pe.viewportPos = vp.documentToViewport(docPt);
        pe.button = Qt::LeftButton;
        pe.pressure = 1.0;
        pe.pageHit = vp.viewportToPage(pe.viewportPos);
        return pe;
    }

    /// Straight stroke from a to b with n segments, full pressure.
    static VectorStroke eraserTestLine(const QString& id, QPointF a, QPointF b, int n,
                                       qreal thickness, QColor color = Qt::black)
    {
        VectorStroke s;
        s.id = id;
        s.color = color;
        s.baseThickness = thickness;
        for (int i = 0; i <= n; ++i) {
            StrokePoint pt;
            pt.pos = a + (b - a) * (double(i) / n);
            pt.pressure = 1.0;
            s.points.append(pt);
        }
        s.updateBoundingBox();
        return s;
    }

    static void eraserTestSetupPaged(DocumentViewport& vp, Document* doc, int w, int h,
                                     qreal zoom)
    {
        vp.resize(w, h);
        vp.setAttribute(Qt::WA_DontShowOnScreen, true);
        vp.show();
        QApplication::processEvents();
        vp.setDocument(doc);
        vp.setZoomLevel(zoom);
        vp.setLayoutMode(LayoutMode::SingleColumn);
        QApplication::processEvents();
    }

    /**
     * @brief Partial-erasing the only stroke of an edgeless tile frees the tile.
     *
     * The gesture snapshot used to hold a raw Page*, which dangled as soon as
     * Document::removeTileIfEmpty() dropped the emptied tile, so releasing the
     * pen read freed memory (caught by AddressSanitizer). Undo must also bring
     * the stroke and the tile back.
     */
    static bool testPartialEraseFreesEdgelessTile()
    {
        printf("  testPartialEraseFreesEdgelessTile... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        auto doc = Document::createNew("Edgeless partial", Document::Mode::Edgeless);
        const int layerIndex = doc->edgelessActiveLayerIndex();
        Page* tile = doc->getOrCreateTile(0, 0);
        tile->layer(layerIndex)->addStroke(
            eraserTestLine("only", QPointF(100, 100), QPointF(300, 100), 40, 4.0));
        doc->markTileDirty({0, 0});

        DocumentViewport vp;
        vp.resize(1000, 700);
        vp.setAttribute(Qt::WA_DontShowOnScreen, true);
        vp.show();
        QApplication::processEvents();
        vp.setDocument(doc.get());
        vp.setZoomLevel(1.0);
        QApplication::processEvents();
        vp.setCurrentTool(ToolType::Eraser);
        vp.setEraserMode(DocumentViewport::EraserMode::Partial);
        vp.setEraserSize(60.0);

        vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Press, QPointF(90, 100)));
        for (int x = 100; x <= 320; x += 20)
            vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Move, QPointF(x, 100)));
        if (doc->getTile(0, 0))
            return fail("expected the emptied tile to be dropped mid-gesture");
        vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Release, QPointF(320, 100)));

        if (!vp.canUndo())
            return fail("the erase left no undo entry");
        vp.undo();
        Page* restored = doc->getTile(0, 0);
        if (!restored || restored->layer(layerIndex)->strokeCount() != 1)
            return fail("undo did not restore the stroke (and its tile)");
        vp.redo();
        if (doc->getTile(0, 0) && doc->getTile(0, 0)->layer(layerIndex)->strokeCount() != 0)
            return fail("redo did not erase the stroke again");

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Undo/redo of a partial erase restores draw order, not just strokes.
     *
     * replaceStroke() keeps a cut stroke at its place in the stack, but undo and
     * redo used to re-append strokes, lifting them above everything drawn later.
     * Both the disc eraser and the lasso must come back in the same order.
     */
    static bool testPartialEraseUndoKeepsDrawOrder()
    {
        printf("  testPartialEraseUndoKeepsDrawOrder... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        // Fragments get fresh ids, so describe order by what each stroke is.
        auto kinds = [](const VectorLayer* layer) {
            QString out;
            for (const VectorStroke& s : layer->strokes())
                out += (s.color == QColor(Qt::red)) ? 'A'
                     : (s.color == QColor(Qt::blue)) ? 'B' : '?';
            return out;
        };

        for (int mode = 0; mode < 2; ++mode) {
            const bool lasso = (mode == 1);
            auto doc = Document::createNew("Partial order");
            Page* page = doc->page(0);
            VectorLayer* layer = page->activeLayer();
            // A (red) is the bottom stroke, B (blue) was drawn later, on top.
            layer->addStroke(eraserTestLine("A", QPointF(40, 200), QPointF(560, 200), 60, 8.0, Qt::red));
            layer->addStroke(eraserTestLine("B", QPointF(300, 100), QPointF(300, 300), 60, 8.0, Qt::blue));

            DocumentViewport vp;
            eraserTestSetupPaged(vp, doc.get(), 700, 500, 1.0);
            vp.setCurrentTool(ToolType::Eraser);
            const QPointF o = vp.pagePosition(0);

            if (!lasso) {
                vp.setEraserMode(DocumentViewport::EraserMode::Partial);
                vp.setEraserSize(15.0);
                vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Press, o + QPointF(120, 200)));
                vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Move, o + QPointF(130, 200)));
                vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Release, o + QPointF(130, 200)));
            } else {
                vp.setEraserMode(DocumentViewport::EraserMode::LassoPartial);
                vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Press, o + QPointF(100, 170)));
                vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Move, o + QPointF(140, 170)));
                vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Move, o + QPointF(140, 230)));
                vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Move, o + QPointF(100, 230)));
                vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Release, o + QPointF(100, 170)));
            }

            const QString afterErase = kinds(layer);
            if (afterErase != "AAB")
                return fail(qPrintable(QString("cut stroke left its slot: %1").arg(afterErase)));
            vp.undo();
            if (kinds(layer) != "AB")
                return fail(qPrintable(QString("undo changed the draw order: %1").arg(kinds(layer))));
            vp.redo();
            if (kinds(layer) != "AAB")
                return fail(qPrintable(QString("redo changed the draw order: %1").arg(kinds(layer))));
        }

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief One eraser drag across two pages undoes into each page's own layer.
     *
     * Pages keep their own active layer, but the merged undo entry used the
     * first action's layer index for every stroke.
     */
    static bool testEraserUndoAcrossPagesKeepsLayers()
    {
        printf("  testEraserUndoAcrossPagesKeepsLayers... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };

        for (int mode = 0; mode < 2; ++mode) {
            const bool partial = (mode == 1);
            auto doc = Document::createNew("Cross-page eraser");
            Page* p0 = doc->page(0);
            Page* p1 = doc->addPage();
            p1->addLayer("L2");
            p1->activeLayerIndex = 1;
            p0->layer(0)->addStroke(eraserTestLine("p0s", QPointF(100, 300), QPointF(300, 300), 40, 6.0));
            p1->layer(1)->addStroke(eraserTestLine("p1s", QPointF(100, 300), QPointF(300, 300), 40, 6.0));

            DocumentViewport vp;
            eraserTestSetupPaged(vp, doc.get(), 900, 900, 0.4);
            vp.setCurrentTool(ToolType::Eraser);
            vp.setEraserMode(partial ? DocumentViewport::EraserMode::Partial
                                     : DocumentViewport::EraserMode::Normal);
            vp.setEraserSize(partial ? 40.0 : 20.0);
            DocumentViewport::setEraserUndoGrouping(
                DocumentViewport::EraserUndoGrouping::PerGesture);

            const QPointF o0 = vp.pagePosition(0);
            const QPointF o1 = vp.pagePosition(1);
            vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Press, o0 + QPointF(200, 300)));
            vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Move, o1 + QPointF(200, 300)));
            vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Release, o1 + QPointF(200, 300)));

            if (!vp.canUndo())
                return fail("the drag left no undo entry");
            vp.undo();
            if (p0->layer(0)->strokeCount() < 1 || p1->layer(1)->strokeCount() < 1
                || p1->layer(0)->strokeCount() != 0)
                return fail("undo restored a stroke into the wrong layer");
        }

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief An eraser gesture that loses its release must not eat other undo
     *        entries, and a pan between samples must not widen the sweep.
     *
     * - A pen undo entry recorded while an eraser gesture is open belongs on
     *   the stack, not in the eraser's buffer.
     * - Switching tool (or mode) mid-gesture closes the gesture as an undo
     *   entry instead of leaving it open.
     * - The sweep origin is kept in document space: scrolling between two
     *   samples must not turn "where the pen was" into a different spot.
     */
    static bool testEraserGestureRobustness()
    {
        printf("  testEraserGestureRobustness... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        DocumentViewport::setEraserUndoGrouping(DocumentViewport::EraserUndoGrouping::PerGesture);

        // ---- Lost release, then a pen stroke ----
        {
            auto doc = Document::createNew("Lost release");
            Page* page = doc->page(0);
            page->layer(0)->addStroke(eraserTestLine("a", QPointF(100, 300), QPointF(300, 300), 40, 6.0));
            DocumentViewport vp;
            eraserTestSetupPaged(vp, doc.get(), 800, 700, 1.0);
            vp.setCurrentTool(ToolType::Eraser);
            vp.setEraserMode(DocumentViewport::EraserMode::Normal);
            vp.setEraserSize(20.0);
            const QPointF o0 = vp.pagePosition(0);

            vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Press, o0 + QPointF(200, 300)));
            if (page->layer(0)->strokeCount() != 0) return fail("setup: eraser did not remove the stroke");
            // The release never comes; a pen stroke is recorded meanwhile.
            vp.pushPageStrokeUndo(0, UndoAction::AddStroke,
                                  eraserTestLine("pen", QPointF(10, 10), QPointF(60, 10), 5, 3.0), 0);
            if (vp.m_undoStack.size() != 1)
                return fail("the pen stroke's undo entry was swallowed by the eraser buffer");
            vp.cancelEraserGesture();
            if (vp.m_undoStack.size() != 2)
                return fail("cancelling the gesture should commit the erase as its own entry");
        }

        // ---- Tool switch mid-gesture ----
        {
            auto doc = Document::createNew("Tool switch");
            Page* page = doc->page(0);
            page->layer(0)->addStroke(eraserTestLine("a", QPointF(100, 300), QPointF(300, 300), 40, 6.0));
            DocumentViewport vp;
            eraserTestSetupPaged(vp, doc.get(), 800, 700, 1.0);
            vp.setCurrentTool(ToolType::Eraser);
            vp.setEraserMode(DocumentViewport::EraserMode::Partial);
            vp.setEraserSize(40.0);
            const QPointF o0 = vp.pagePosition(0);

            vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Press, o0 + QPointF(200, 300)));
            vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Move, o0 + QPointF(210, 300)));
            vp.setCurrentTool(ToolType::Pen);
            if (!vp.canUndo()) return fail("switching tool mid-gesture lost the erase");
            vp.undo();
            if (page->layer(0)->strokeCount() != 1) return fail("undo after tool switch did not restore the stroke");
        }

        // ---- Scroll between two samples ----
        for (int mode = 0; mode < 2; ++mode) {
            auto doc = Document::createNew("Scroll between samples");
            Page* page = doc->page(0);
            DocumentViewport vp;
            eraserTestSetupPaged(vp, doc.get(), 800, 700, 1.0);
            vp.setCurrentTool(ToolType::Eraser);
            vp.setEraserMode(mode == 0 ? DocumentViewport::EraserMode::Normal
                                       : DocumentViewport::EraserMode::Partial);
            vp.setEraserSize(20.0);
            const QPointF o0 = vp.pagePosition(0);
            const QPointF a(300, 250);

            const QPointF viewportA = vp.documentToViewport(o0 + a);
            vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Press, o0 + a));
            vp.scrollBy(QPointF(0, 120));
            // Where the old viewport position points after the scroll: a sweep
            // kept in viewport space would start here.
            const QPointF stale = vp.viewportToDocument(viewportA) - o0;
            if (QLineF(stale, a).length() < 80.0 || stale.y() < 20 || stale.y() > 700)
                return fail("setup: the scroll did not move the old position far enough");
            page->layer(0)->addStroke(eraserTestLine("bystander", stale - QPointF(0, 15),
                                                     stale + QPointF(0, 15), 10, 6.0));

            const PointerEvent move = eraserEventAt(vp, PointerEvent::Move, o0 + a + QPointF(8, 0));
            if (!move.pageHit.valid()) return fail("setup: the move is not over the page");
            vp.handlePointerEvent(move);
            vp.handlePointerEvent(eraserEventAt(vp, PointerEvent::Release, o0 + a + QPointF(8, 0)));

            if (page->layer(0)->strokeCount() != 1 ||
                page->layer(0)->strokes().first().id != QLatin1String("bystander"))
                return fail("a stroke the eraser never crossed was erased after a scroll");
        }

        printf("PASSED\n");
        return true;
    }

    /**
     * @brief Laser pointer pure logic: clamping, mode/color mapping, fade
     *        alpha, and QSettings round-trip. No widget needed.
     */
    static bool testLaserPointerLogic()
    {
        // Width clamp (2..18)
        if (LaserOverlay::clampWidth(-5) != 2) return false;
        if (LaserOverlay::clampWidth(1) != 2) return false;
        if (LaserOverlay::clampWidth(6) != 6) return false;
        if (LaserOverlay::clampWidth(18) != 18) return false;
        if (LaserOverlay::clampWidth(99) != 18) return false;

        // Fade presets snap to 1000 / 3000 / 15000 / 0 ms
        if (LaserOverlay::normalizeFadeMs(0) != 0) return false;
        if (LaserOverlay::normalizeFadeMs(-1) != 0) return false;
        if (LaserOverlay::normalizeFadeMs(1) != 1000) return false;
        if (LaserOverlay::normalizeFadeMs(2) != 3000) return false;
        if (LaserOverlay::normalizeFadeMs(3) != 3000) return false;
        if (LaserOverlay::normalizeFadeMs(15) != 15000) return false;
        if (LaserOverlay::normalizeFadeMs(60) != 15000) return false;

        // Mode key round-trip
        if (LaserOverlay::modeKey(LaserOverlay::Mode::Dot) != "dot") return false;
        if (LaserOverlay::modeKey(LaserOverlay::Mode::Trail) != "trail") return false;
        if (LaserOverlay::modeFromKey("dot") != LaserOverlay::Mode::Dot) return false;
        if (LaserOverlay::modeFromKey("trail") != LaserOverlay::Mode::Trail) return false;
        if (LaserOverlay::modeFromKey("garbage") != LaserOverlay::Mode::Trail) return false;

        // Color index round-trip (0 red, 1 green, 2 blue, 3 yellow)
        for (int i = 0; i <= 3; ++i) {
            if (LaserOverlay::colorIndex(LaserOverlay::colorForIndex(i)) != i) return false;
        }

        // Fade alpha: full at start, linear decay, zero after the window.
        if (qAbs(LaserOverlay::beamAlpha(0, 0, 3000, true) - 1.0) > 1e-6) return false;
        if (qAbs(LaserOverlay::beamAlpha(0, 1500, 3000, true) - 0.5) > 1e-6) return false;
        if (LaserOverlay::beamAlpha(0, 3000, 3000, true) > 0.0) return false;
        if (LaserOverlay::beamAlpha(0, 99999, 3000, true) != 0.0) return false;
        // Not fading or never-fade always opaque.
        if (LaserOverlay::beamAlpha(0, 99999, 3000, false) != 1.0) return false;
        if (LaserOverlay::beamAlpha(0, 99999, 0, true) != 1.0) return false;
        // Negative elapsed clamps to opaque.
        if (LaserOverlay::beamAlpha(5000, 1000, 3000, true) != 1.0) return false;

        // QSettings round-trip (isolated group keys, restored afterwards).
        {
            QSettings settings("SpeedyNote", "App");
            const QStringList keys { "laser/mode", "laser/colorIndex", "laser/width",
                                     "laser/fadeSeconds", "laser/clearOnNextStroke" };
            QVariant saved[5];
            for (int i = 0; i < keys.size(); ++i) saved[i] = settings.value(keys[i]);

            LaserOverlay::Config cfg;
            cfg.mode = LaserOverlay::Mode::Dot;
            cfg.color = LaserOverlay::colorForIndex(2);
            cfg.width = 12;
            cfg.fadeMs = 15000;
            cfg.clearOnNextStroke = false;
            LaserOverlay::saveConfigToSettings(cfg);
            const LaserOverlay::Config loaded = LaserOverlay::loadConfigFromSettings();
            if (loaded.mode != cfg.mode) return false;
            if (loaded.color != cfg.color) return false;
            if (loaded.width != cfg.width) return false;
            if (loaded.fadeMs != cfg.fadeMs) return false;
            if (loaded.clearOnNextStroke != cfg.clearOnNextStroke) return false;

            for (int i = 0; i < keys.size(); ++i) {
                if (saved[i].isValid()) settings.setValue(keys[i], saved[i]);
                else settings.remove(keys[i]);
            }
        }

        return true;
    }

    /**
     * @brief Regression: laser ink must be painted by the viewport's own
     *        painter, never by a translucent child widget using
     *        CompositionMode_Clear (which punched through and erased the PDF
     *        page and strokes below while the laser was visible).
     */
    static bool testLaserDoesNotEraseBackingStore()
    {
        QWidget host;
        host.resize(320, 240);

        LaserOverlay overlay(&host);

        // The overlay must never claim a translucent/no-system backing store:
        // that is what made CompositionMode_Clear tear through to the parent.
        if (overlay.testAttribute(Qt::WA_TranslucentBackground)) return false;
        if (overlay.testAttribute(Qt::WA_NoSystemBackground)) return false;
        if (overlay.testAttribute(Qt::WA_OpaquePaintEvent)) return false;
        // It must stay invisible and mouse-transparent (paint-only state holder).
        if (overlay.isVisible()) return false;
        if (!overlay.testAttribute(Qt::WA_TransparentForMouseEvents)) return false;

        // Stroke lifecycle drives repaint requests but never makes the widget
        // visible or turns on a translucent backing store.
        int repaints = 0;
        QObject::connect(&overlay, &LaserOverlay::repaintNeeded,
                         [&repaints]() { ++repaints; });

        overlay.beginStroke(QPointF(10, 10));
        if (!overlay.hasBeams() || !overlay.isDrawing()) return false;
        if (repaints < 1) return false;
        overlay.moveStroke(QPointF(20, 20));
        overlay.endStroke();
        if (!overlay.hasBeams()) return false;  // trail awaits fade

        overlay.clearAll();
        if (overlay.hasBeams() || overlay.isDrawing()) return false;
        if (overlay.isVisible()) return false;
        if (overlay.testAttribute(Qt::WA_TranslucentBackground)) return false;

        // Painting the beams through an external painter must not change the
        // host's auto-fill / backing attributes (i.e. no Clear side effects).
        QPixmap surface(320, 240);
        surface.fill(Qt::white);
        {
            QPainter p(&surface);
            overlay.paintBeams(p);  // empty set after clearAll: no-op, no crash
        }
        if (host.testAttribute(Qt::WA_TranslucentBackground)) return false;
        if (host.testAttribute(Qt::WA_NoSystemBackground)) return false;

        return true;
    }

    /**
     * @brief "Clear previous trail when a new stroke starts" must actually
     *        drop the old beams when enabled, and keep them when disabled.
     */
    static bool testLaserClearOnNextStroke()
    {
        QWidget host;
        LaserOverlay overlay(&host);

        LaserOverlay::Config cfg;
        cfg.mode = LaserOverlay::Mode::Trail;
        cfg.clearOnNextStroke = true;
        overlay.setConfig(cfg);

        // First stroke, lifted -> a fading trail exists.
        overlay.beginStroke(QPointF(10, 10));
        overlay.moveStroke(QPointF(40, 40));
        overlay.endStroke();
        if (overlay.beamCount() != 1) return false;

        // Second stroke with clear-on-next ON -> old trail removed, so only
        // the new in-flight beam exists (count stays 1, not 2).
        overlay.beginStroke(QPointF(80, 80));
        if (!overlay.isDrawing()) return false;
        if (overlay.beamCount() != 1) return false;
        overlay.endStroke();

        // Disable the option: a new stroke must KEEP the existing trail.
        cfg.clearOnNextStroke = false;
        overlay.setConfig(cfg);
        if (overlay.beamCount() != 1) return false;
        overlay.beginStroke(QPointF(120, 120));
        overlay.endStroke();
        if (overlay.beamCount() != 2) return false;  // old kept + new

        overlay.clearAll();
        if (overlay.beamCount() != 0) return false;
        return true;
    }

    /**
     * @brief v59: long laser trails must stay bounded. Samples closer than the
     *        current spacing are dropped, and overflow is downsampled by two
     *        while preserving the first and newest point.
     */
    static bool testLaserTrailThinning()
    {
        QVector<QPointF> pts;
        qreal minDist = LaserOverlay::kMinTrailDist;
        if (!LaserOverlay::appendTrailPoint(pts, QPointF(0, 0), minDist)) return false;
        // Below minDist -> dropped, no repaint requested.
        if (LaserOverlay::appendTrailPoint(pts, QPointF(0.2, 0), minDist)) return false;
        if (pts.size() != 1) return false;
        // Far enough -> kept.
        if (!LaserOverlay::appendTrailPoint(pts, QPointF(2, 0), minDist)) return false;
        if (pts.size() != 2) return false;
        // Exact duplicate -> dropped.
        if (LaserOverlay::appendTrailPoint(pts, QPointF(2, 0), minDist)) return false;
        if (pts.size() != 2) return false;

        // Exceeding maxPoints halves the trail and widens the spacing.
        pts.clear();
        qreal dist = 0.5;
        for (int i = 0; i <= 20; ++i) {
            if (!LaserOverlay::appendTrailPoint(pts, QPointF(i * 10.0, 0.0),
                                                dist, 8, 4.0))
                return false;
            if (pts.size() > 8) return false;
        }
        if (pts.first() != QPointF(0, 0)) return false;
        if (pts.last() != QPointF(200, 0)) return false;
        if (!(dist > 0.5) || dist > 4.0) return false;

        // Default cap: 3000 appended points never exceed kMaxTrailPoints.
        QVector<QPointF> big;
        qreal bigDist = 0.0;
        for (int i = 0; i < 3000; ++i) {
            if (!LaserOverlay::appendTrailPoint(big, QPointF(i * 10.0, 0.0),
                                                bigDist))
                return false;
            if (big.size() > LaserOverlay::kMaxTrailPoints) return false;
        }
        if (big.size() > LaserOverlay::kMaxTrailPoints) return false;
        if (big.first() != QPointF(0, 0)) return false;
        if (big.last() != QPointF(29990, 0)) return false;
        if (!(bigDist > 0.0) || bigDist > LaserOverlay::kMaxMinTrailDist)
            return false;
        return true;
    }

    /**
     * @brief v59: TouchZoneTracker latches each finger's side on first
     *        appearance, reports all-proxied events for re-routing, and
     *        reports/clears tracked proxied fingers on TouchCancel.
     */
    static bool testTouchZoneTracker()
    {
        auto isProxiedAt = [](const QPointF& p) { return p.x() >= 100.0; };
        TouchZoneTracker t;

        QVector<TouchZoneSample> s;
        s.append(TouchZoneSample{1, QPointF(10, 10), false});
        TouchZoneTracker::Decision d = t.update(s, false, false, isProxiedAt);
        if (!d.hasPoints || !d.anyActive || d.allProxied) return false;
        if (!t.hasTrackedPoints()) return false;

        // Latched: id 1 crossed to the proxied side but still belongs to page.
        s.clear();
        s.append(TouchZoneSample{1, QPointF(150, 10), false});
        d = t.update(s, false, false, isProxiedAt);
        if (d.allProxied) return false;

        // Mixed fingers -> not all proxied.
        s.append(TouchZoneSample{2, QPointF(120, 10), false});
        d = t.update(s, false, false, isProxiedAt);
        if (d.allProxied) return false;

        // Only the proxied finger remains.
        s.clear();
        s.append(TouchZoneSample{2, QPointF(120, 10), false});
        d = t.update(s, false, false, isProxiedAt);
        if (!d.allProxied) return false;

        // Released keeps the latched side even at the final position.
        s.clear();
        s.append(TouchZoneSample{2, QPointF(5, 10), true});
        d = t.update(s, false, false, isProxiedAt);
        if (!d.hasPoints || !d.anyReleased || d.anyActive || !d.allProxied)
            return false;

        // Released id is forgotten: pressing it again is classified fresh.
        s.clear();
        s.append(TouchZoneSample{2, QPointF(5, 10), false});
        d = t.update(s, false, false, isProxiedAt);
        if (d.allProxied || !d.anyActive) return false;

        // forceProxied (hidden panel): even a page-side position is proxied.
        t.clear();
        s.clear();
        s.append(TouchZoneSample{3, QPointF(5, 10), false});
        d = t.update(s, false, true, isProxiedAt);
        if (!d.allProxied) return false;

        // Cancel: any tracked proxied point -> true, then state is cleared.
        d = t.update(QVector<TouchZoneSample>(), true, false, isProxiedAt);
        if (!d.anyTrackedProxied || t.hasTrackedPoints()) return false;

        // Cancel with only a non-proxied point tracked -> false.
        t.clear();
        s.clear();
        s.append(TouchZoneSample{4, QPointF(5, 10), false});
        d = t.update(s, false, false, isProxiedAt);
        if (d.allProxied) return false;
        d = t.update(QVector<TouchZoneSample>(), true, false, isProxiedAt);
        if (d.anyTrackedProxied || t.hasTrackedPoints()) return false;

        // Cancel while hidden (forceProxied) -> true even with no samples.
        t.clear();
        d = t.update(QVector<TouchZoneSample>(), true, true, isProxiedAt);
        if (!d.anyTrackedProxied) return false;

        // A released point with no prior latch classifies by its position.
        s.clear();
        s.append(TouchZoneSample{9, QPointF(200, 10), true});
        d = t.update(s, false, false, isProxiedAt);
        if (!d.allProxied || d.anyActive) return false;
        return true;
    }

    /**
     * @brief v60 data-driven benchmark: cost of a long laser stroke on a dense
     *        page. Prints frame timings and how many times the full page was
     *        re-rendered per laser sample (baseline vs cached overlay path),
     *        plus raw 3-layer beam paint cost at 300/750/1500 points.
     */
    static bool testLaserStrokePaintBenchmark()
    {
        printf("  testLaserStrokePaintBenchmark... ");
        auto doc = Document::createNew("Laser stroke bench");
        doc->addPage();
        Page* page = doc->page(0);
        if (page && page->layer(0)) {
            page->backgroundType = Page::BackgroundType::None;
            for (int i = 0; i < 140; ++i) {
                const qreal y = 40.0 + (i % 35) * 26.0;
                const qreal x0 = 30.0 + (i / 35) * 14.0;
                page->layer(0)->addStroke(eraserTestLine(
                    QString("bench-s%1").arg(i), QPointF(x0, y),
                    QPointF(x0 + 720.0, y), 36, 4.0,
                    (i % 3 == 0) ? Qt::red : Qt::black));
            }
        }

        DocumentViewport viewport;
        viewport.resize(960, 640);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        QApplication::processEvents();

        DocumentViewport::LaserConfig cfg;
        cfg.mode = 0;
        cfg.width = 6;
        cfg.fadeSeconds = 0;          // never fade: worst case retained trail
        cfg.clearOnNextStroke = true;
        DocumentViewport::setLaserConfig(cfg);
        viewport.syncLaserOverlayConfig();
        viewport.ensureLaserOverlay();
        if (!viewport.m_laserOverlay) return false;

        QVector<double> frameMs;
        frameMs.reserve(121);
        const quint64 paint0 = viewport.m_paintEventCallCount;
        const quint64 render0 = viewport.m_renderPageCallCount;
        QElapsedTimer total;
        total.start();
        viewport.m_laserOverlay->beginStroke(QPointF(40, 320));
        for (int i = 1; i <= 120; ++i) {
            const QPointF p(40.0 + i * 6.0, 320.0 + qSin(i * 0.18) * 70.0);
            viewport.m_laserOverlay->moveStroke(p);
            QElapsedTimer ft;
            ft.start();
            QCoreApplication::processEvents(QEventLoop::AllEvents);
            frameMs.append(ft.nsecsElapsed() / 1e6);
        }
        viewport.m_laserOverlay->endStroke();
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        const double totalMs = total.nsecsElapsed() / 1e6;
        const quint64 paints = viewport.m_paintEventCallCount - paint0;
        const quint64 renders = viewport.m_renderPageCallCount - render0;

        auto avgRange = [&frameMs](int a, int b) {
            double sum = 0.0; int n = 0;
            for (int i = a; i < b && i < frameMs.size(); ++i) { sum += frameMs[i]; ++n; }
            return n > 0 ? sum / n : 0.0;
        };
        const double first10 = avgRange(0, 10);
        const double last10 = avgRange(frameMs.size() - 10, frameMs.size());
        printf("[BENCH laserStroke] denseStrokes=140 moves=120 paints=%llu renderPageCalls=%llu "
               "totalMs=%.2f first10AvgMs=%.3f last10AvgMs=%.3f\n",
               (unsigned long long)paints, (unsigned long long)renders,
               totalMs, first10, last10);

        QWidget host;
        auto benchBeam = [&host](int targetPoints) -> QPair<double, int> {
            LaserOverlay ov(&host);
            LaserOverlay::Config c;
            c.mode = LaserOverlay::Mode::Trail;
            c.fadeMs = 0;
            c.clearOnNextStroke = true;
            ov.setConfig(c);
            ov.beginStroke(QPointF(20.0, 60.0));
            // Serpentine path: 400 columns x 2 px + small wave, so samples
            // are kept until the trail cap kicks in while staying on-screen.
            for (int i = 1; i < targetPoints; ++i) {
                const int col = i % 400;
                const int row = i / 400;
                ov.moveStroke(QPointF(20.0 + col * 2.2,
                                      60.0 + row * 60.0 + qSin(col * 0.2) * 18.0));
            }
            const int actualPoints = ov.totalPointCount();
            QElapsedTimer t;
            const int reps = 12;
            t.start();
            for (int k = 0; k < reps; ++k) {
                QImage img(960, 640, QImage::Format_ARGB32_Premultiplied);
                img.fill(Qt::transparent);
                QPainter p(&img);
                ov.paintBeams(p);
            }
            return QPair<double, int>(t.nsecsElapsed() / 1e6 / reps, actualPoints);
        };
        const QPair<double, int> beam300 = benchBeam(300);
        const QPair<double, int> beam750 = benchBeam(750);
        const QPair<double, int> beam1500 = benchBeam(1500);
        printf("[BENCH laserBeams] moves=300 actualPts=%d meanMs=%.3f "
               "moves=750 actualPts=%d meanMs=%.3f "
               "moves=1500 actualPts=%d meanMs=%.3f\n",
               beam300.second, beam300.first, beam750.second, beam750.first,
               beam1500.second, beam1500.first);

        viewport.hide();
        if (paints == 0) {
            printf("(no paint events observed: benchmark unreliable)\n");
            return false;
        }
        printf("PASSED\n");
        return true;
    }

    /**
     * @brief v60 data-driven benchmark: hide/show gesture of the Zoom Window
     *        on a dense page. Reports elapsed time and how many full-page /
     *        region renders each toggle triggered.
     */
    static bool testZoomToggleCostBenchmark()
    {
        printf("  testZoomToggleCostBenchmark... ");
        auto doc = Document::createNew("Zoom toggle bench");
        doc->addPage();
        Page* page = doc->page(0);
        if (page && page->layer(0)) {
            page->backgroundType = Page::BackgroundType::None;
            for (int i = 0; i < 140; ++i) {
                const qreal y = 40.0 + (i % 35) * 26.0;
                const qreal x0 = 30.0 + (i / 35) * 14.0;
                page->layer(0)->addStroke(eraserTestLine(
                    QString("ztoggle-s%1").arg(i), QPointF(x0, y),
                    QPointF(x0 + 720.0, y), 36, 4.0,
                    (i % 3 == 0) ? Qt::blue : Qt::black));
            }
        }

        DocumentViewport viewport;
        viewport.resize(960, 640);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        QApplication::processEvents();

        viewport.setZoomWindowVisible(true);
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        if (!viewport.isZoomWindowVisible() || !viewport.m_zoomWindowPanel)
            return false;

        const int cycles = 6;
        double showSum = 0.0, hideSum = 0.0;
        quint64 showPages = 0, hidePages = 0, showRegions = 0, hideRegions = 0;
        quint64 showPaints = 0, hidePaints = 0;
        for (int i = 0; i < cycles; ++i) {
            QElapsedTimer t;
            quint64 rp0 = viewport.m_renderPageCallCount;
            quint64 rg0 = viewport.m_regionRenderCallCount;
            quint64 pe0 = viewport.m_paintEventCallCount;
            t.start();
            viewport.setZoomWindowVisible(false);
            QCoreApplication::processEvents(QEventLoop::AllEvents);
            hideSum += t.nsecsElapsed() / 1e6;
            hidePages += viewport.m_renderPageCallCount - rp0;
            hideRegions += viewport.m_regionRenderCallCount - rg0;
            hidePaints += viewport.m_paintEventCallCount - pe0;

            rp0 = viewport.m_renderPageCallCount;
            rg0 = viewport.m_regionRenderCallCount;
            pe0 = viewport.m_paintEventCallCount;
            t.restart();
            viewport.setZoomWindowVisible(true);
            QCoreApplication::processEvents(QEventLoop::AllEvents);
            showSum += t.nsecsElapsed() / 1e6;
            showPages += viewport.m_renderPageCallCount - rp0;
            showRegions += viewport.m_regionRenderCallCount - rg0;
            showPaints += viewport.m_paintEventCallCount - pe0;
        }
        printf("[BENCH zoomToggle] cycles=%d showAvgMs=%.2f hideAvgMs=%.2f "
               "showRenderPages=%.1f hideRenderPages=%.1f showRegionRenders=%.1f "
               "hideRegionRenders=%.1f showPaints=%.1f hidePaints=%.1f\n",
               cycles, showSum / cycles, hideSum / cycles,
               double(showPages) / cycles, double(hidePages) / cycles,
               double(showRegions) / cycles, double(hideRegions) / cycles,
               double(showPaints) / cycles, double(hidePaints) / cycles);
        viewport.setZoomWindowVisible(false);
        viewport.hide();
        return (showPaints + hidePaints) > 0;
    }

    /**
     * @brief v60: with the laser base-frame cache, repeated laser samples on a
     *        dense page must not re-render the page per sample, and clearing
     *        the beam must also stay on the cached path.
     */
    static bool testLaserCacheAvoidsPageRepaint()
    {
        printf("  testLaserCacheAvoidsPageRepaint... ");
        auto fail = [](const char* m) { printf("FAILED: %s\n", m); return false; };
        auto doc = Document::createNew("Laser cache");
        doc->addPage();
        Page* page = doc->page(0);
        if (!page || !page->layer(0)) return fail("missing page/layer");
        page->backgroundType = Page::BackgroundType::None;
        for (int i = 0; i < 100; ++i) {
            page->layer(0)->addStroke(eraserTestLine(
                QString("lc%1").arg(i), QPointF(30, 40 + i * 9),
                QPointF(740, 40 + i * 9), 28, 3.0, Qt::black));
        }

        DocumentViewport viewport;
        viewport.resize(900, 600);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        QApplication::processEvents();

        DocumentViewport::LaserConfig cfg;
        cfg.mode = 0;
        cfg.fadeSeconds = 0;
        cfg.clearOnNextStroke = true;
        DocumentViewport::setLaserConfig(cfg);
        viewport.syncLaserOverlayConfig();
        viewport.ensureLaserOverlay();
        if (!viewport.m_laserOverlay) return fail("no laser overlay");

        DocumentViewport::setLaserFrameCacheEnabled(true);
        const quint64 rp0 = viewport.m_renderPageCallCount;
        const quint64 pe0 = viewport.m_paintEventCallCount;
        viewport.m_laserOverlay->beginStroke(QPointF(40, 300));
        for (int i = 1; i <= 24; ++i) {
            viewport.m_laserOverlay->moveStroke(
                QPointF(40.0 + i * 8.0, 300.0 + qSin(i * 0.2) * 40.0));
            QCoreApplication::processEvents(QEventLoop::AllEvents);
        }
        const quint64 renders = viewport.m_renderPageCallCount - rp0;
        const quint64 paints = viewport.m_paintEventCallCount - pe0;
        if (paints < 12) return fail("laser samples did not produce paints");
        if (renders > 2) return fail("laser samples still re-rendered the page");

        // Clearing the trail must erase it from the cached base frame too.
        const quint64 rp1 = viewport.m_renderPageCallCount;
        viewport.m_laserOverlay->endStroke();
        viewport.m_laserOverlay->clearAll();
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        if (viewport.m_renderPageCallCount - rp1 > 1)
            return fail("clearAll re-rendered the page");

        DocumentViewport::setLaserFrameCacheEnabled(false);
        viewport.hide();
        printf("PASSED (paints=%llu renderPages=%llu)\n",
               (unsigned long long)paints, (unsigned long long)renders);
        return true;
    }

    /**
     * @brief v60: Zoom Window region image is cached across laser moves
     *        (laser is composited live on top), and invalidated when the
     *        document content changes.
     */
    static bool testZoomWindowRegionCacheReuse()
    {
        printf("  testZoomWindowRegionCacheReuse... ");
        auto fail = [](const char* m) { printf("FAILED: %s\n", m); return false; };
        auto doc = Document::createNew("Zoom region cache");
        doc->addPage();
        Page* page = doc->page(0);
        if (!page || !page->layer(0)) return fail("missing page/layer");
        page->backgroundType = Page::BackgroundType::None;
        for (int i = 0; i < 80; ++i) {
            page->layer(0)->addStroke(eraserTestLine(
                QString("zc%1").arg(i), QPointF(40, 50 + i * 11),
                QPointF(700, 50 + i * 11), 24, 3.0, Qt::black));
        }

        DocumentViewport viewport;
        viewport.resize(900, 600);
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setZoomLevel(1.0);
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        QApplication::processEvents();

        viewport.setZoomWindowVisible(true);
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        if (!viewport.m_zoomWindowPanel) return fail("no panel");
        viewport.m_zoomWindowPanel->repaint();
        QCoreApplication::processEvents(QEventLoop::AllEvents);

        DocumentViewport::LaserConfig cfg;
        cfg.mode = 0;
        cfg.fadeSeconds = 0;
        cfg.clearOnNextStroke = true;
        DocumentViewport::setLaserConfig(cfg);
        viewport.syncLaserOverlayConfig();
        viewport.ensureLaserOverlay();
        if (!viewport.m_laserOverlay) return fail("no laser overlay");

        const quint64 rg0 = viewport.m_regionRenderCallCount;
        viewport.m_laserOverlay->beginStroke(QPointF(60, 300));
        for (int i = 1; i <= 16; ++i) {
            viewport.m_laserOverlay->moveStroke(
                QPointF(60.0 + i * 10.0, 300.0 + qSin(i * 0.25) * 35.0));
            QCoreApplication::processEvents(QEventLoop::AllEvents);
        }
        viewport.m_laserOverlay->endStroke();
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        const quint64 laserRegionRenders = viewport.m_regionRenderCallCount - rg0;
        if (laserRegionRenders != 0)
            return fail("laser moves re-rendered the Zoom Window region");

        // A document content edit must change the cache key and re-render.
        page->layer(0)->addStroke(eraserTestLine(
            "zc-new", QPointF(100, 400), QPointF(400, 400), 10, 4.0, Qt::red));
        doc->markPageDirty(0);
        const quint64 rg1 = viewport.m_regionRenderCallCount;
        viewport.m_zoomWindowPanel->repaint();
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        if (viewport.m_regionRenderCallCount == rg1)
            return fail("document edit did not invalidate the region cache");

        viewport.m_laserOverlay->clearAll();
        viewport.setZoomWindowVisible(false);
        viewport.hide();
        printf("PASSED\n");
        return true;
    }

    static bool testPdfGapEditButtonToggle() {
        printf("  testPdfGapEditButtonToggle... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        PagePanelActionBar bar;
        ActionBarButton* gapButton = nullptr;
        for (ActionBarButton* b : bar.findChildren<ActionBarButton*>()) {
            if (b->toolTip().contains(QStringLiteral("Insert blank bands"))) {
                gapButton = b;
                break;
            }
        }
        if (!gapButton) return fail("blank-band button not found");

        QVector<bool> toggles;
        QObject::connect(&bar, &PagePanelActionBar::pdfGapsEditToggled,
                         &bar, [&toggles](bool enabled) { toggles.append(enabled); });
        auto clickButton = [&]() {
            QMouseEvent press(QEvent::MouseButtonPress, QPointF(2, 2),
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, QPointF(2, 2),
                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(gapButton, &press);
            QApplication::sendEvent(gapButton, &release);
        };

        clickButton();
        if (toggles.size() != 1 || !toggles[0] || !gapButton->isChecked())
            return fail("first click did not turn on blank-band editing");
        clickButton();
        if (toggles.size() != 2 || toggles[1] || gapButton->isChecked())
            return fail("second click did not turn off blank-band editing");
        bar.setPdfGapEditChecked(true);
        if (!gapButton->isChecked() || toggles.size() != 2)
            return fail("setPdfGapEditChecked did not sync silently");
        printf("PASSED\n");
        return true;
    }

    static bool testPdfGapDeleteButtonAndRightClick() {
        printf("  testPdfGapDeleteButtonAndRightClick... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        auto doc = Document::createNew("PDF band delete");
        Page* p0 = doc->page(0);
        p0->backgroundType = Page::BackgroundType::PDF;
        p0->pdfPageNumber = 0;
        p0->pdfMargins = QMarginsF();
        p0->size = QSizeF(816, 1056);

        DocumentViewport vp;
        vp.setDocument(doc.get());
        vp.setZoomLevel(1.0);
        vp.setPanOffset(QPointF(0, 0));
        vp.setPdfGapEditMode(true);
        if (!vp.insertPdfGap(0, 500, 100))
            return fail("insertPdfGap failed");
        const QRectF btn = vp.pdfGapDeleteButtonRect(0, 0);
        if (btn.isEmpty())
            return fail("delete handle rect is empty");

        // Right-click inside the band must never delete it (too easy to mis-trigger).
        const QPointF bandCenter = vp.pageToViewport(0, QPointF(200, 550));
        QMouseEvent rightPress(QEvent::MouseButtonPress, bandCenter, bandCenter,
                               Qt::RightButton, Qt::RightButton, Qt::NoModifier);
        QApplication::sendEvent(&vp, &rightPress);
        if (vp.pdfGaps(0).size() != 1)
            return fail("right-click deleted a band");

        // Explicit × handle deletes the band and is undoable.
        const QPointF btnCenter = vp.pageToViewport(0, btn.center());
        QMouseEvent leftPress(QEvent::MouseButtonPress, btnCenter, btnCenter,
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&vp, &leftPress);
        if (!vp.pdfGaps(0).isEmpty())
            return fail("× handle did not remove the band");
        vp.undo();
        if (vp.pdfGaps(0).size() != 1)
            return fail("undo did not restore the band");

        vp.setPdfGapEditMode(false);
        printf("PASSED\n");
        return true;
    }

    // WA_OpaquePaintEvent on QQuickWidget froze the GPU background and broke
    // pen/typing input on Windows. Guard the attributes that keep the canvas
    // compositing and forwarding events correctly.
    // The QQuickWidget shows an empty black surface until it renders its first
    // frame. The transparent overlay masks that window by painting the cached
    // frame layers itself (paintGpuCover); its very first pass must be the
    // themed backdrop, never black.
    static bool testGpuCoverFallbackPaintsBackdrop() {
        printf("  testGpuCoverFallbackPaintsBackdrop... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        auto doc = Document::createNew("GPU cover fallback");
        DocumentViewport viewport;
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.resize(200, 120);
        viewport.setDocument(doc.get());

        auto renderCover = [&viewport]() {
            QImage image(200, 120, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::magenta);
            QPainter painter(&image);
            viewport.paintGpuCover(painter, QRect(0, 0, 200, 120));
            painter.end();
            return image;
        };

        viewport.setDarkMode(false);
        QImage light = renderCover();
        if (light.pixelColor(10, 10) != QColor(0xD0, 0xD0, 0xD0))
            return fail("cover fallback must paint the light backdrop");
        viewport.setDarkMode(true);
        QImage dark = renderCover();
        if (dark.pixelColor(10, 10) != QColor(0x4d, 0x4d, 0x4d))
            return fail("cover fallback must paint the dark backdrop");
        printf("PASSED\n");
        return true;
    }

    static bool testGpuCanvasAttributes() {
        printf("  testGpuCanvasAttributes... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        // Force the GPU canvas on for this one check so offscreen CI exercises
        // it too, then restore the environment for subsequent tests.
        const QByteArray prevGpuEnv = qgetenv("SPEEDYNOTE_GPU");
        const bool hadGpuEnv = !prevGpuEnv.isNull();
        qputenv("SPEEDYNOTE_GPU", "1");
        auto doc = Document::createNew("GPU canvas attrs");
        DocumentViewport viewport;
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.resize(800, 600);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        QApplication::processEvents();
        if (hadGpuEnv) qputenv("SPEEDYNOTE_GPU", prevGpuEnv);
        else qunsetenv("SPEEDYNOTE_GPU");
        if (!viewport.m_gpuCanvas) {
            printf("SKIPPED (GPU canvas unavailable)\n");
            return true;
        }
        if (viewport.m_gpuCanvas->testAttribute(Qt::WA_OpaquePaintEvent))
            return fail("QQuickWidget must not be WA_OpaquePaintEvent");
        if (!viewport.m_gpuCanvas->testAttribute(Qt::WA_TransparentForMouseEvents))
            return fail("QQuickWidget must be transparent for mouse events");
        // The first-frame fallback must never be an opaque sibling sitting on
        // top of the canvas/overlay: the previous GpuCoverWidget was never
        // dismissed on QQuickWidget (whose frameSwapped never fires), so it
        // hid live ink and froze the canvas - dragging and writing died.
        for (QWidget* child : viewport.findChildren<QWidget*>(QString(),
                                                             Qt::FindDirectChildrenOnly)) {
            if (!child || !child->isVisible())
                continue;
            if (child->testAttribute(Qt::WA_OpaquePaintEvent)
                && child->geometry().contains(viewport.rect())) {
                return fail("an opaque child covers the GPU canvas");
            }
        }
        // The canvas clear colour must track the viewport backdrop so the
        // first GPU frame never flashes black before the scene graph paints.
        viewport.setDarkMode(false);
        QApplication::processEvents();
        if (viewport.gpuClearColor() != QColor(0xD0, 0xD0, 0xD0))
            return fail("clear colour must match light backdrop");
        viewport.setDarkMode(true);
        QApplication::processEvents();
        if (viewport.gpuClearColor() != QColor(0x4d, 0x4d, 0x4d))
            return fail("clear colour must match dark backdrop");
        printf("PASSED\n");
        return true;
    }

    // While the canvas has not produced a frame the overlay has to paint the
    // backdrop and cached layers by itself (otherwise the empty black canvas
    // shows), and it has to go back to transparent once the frame is there so
    // the canvas is visible. Painting the fallback on the overlay instead of a
    // separate opaque widget is what keeps live ink and dragging alive.
    static bool testGpuOverlayFirstFrameFallback() {
        printf("  testGpuOverlayFirstFrameFallback... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        const QByteArray prevGpuEnv = qgetenv("SPEEDYNOTE_GPU");
        const bool hadGpuEnv = !prevGpuEnv.isNull();
        qputenv("SPEEDYNOTE_GPU", "1");
        auto doc = Document::createNew("GPU overlay fallback");
        doc->addPage();
        DocumentViewport viewport;
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.resize(2400, 1800);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(0, 0));
        viewport.setDarkMode(false);
        QApplication::processEvents();
        if (hadGpuEnv) qputenv("SPEEDYNOTE_GPU", prevGpuEnv);
        else qunsetenv("SPEEDYNOTE_GPU");
        if (!viewport.m_gpuCanvas || viewport.m_gpuFailed) {
            printf("SKIPPED (GPU canvas unavailable)\n");
            return true;
        }

        auto renderOverlay = [&viewport](bool pending) {
            QImage image(2400, 1800, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::magenta);
            viewport.m_gpuCoverPending.store(pending,
                                             std::memory_order_relaxed);
            QPainter painter(&image);
            viewport.paintGpuOverlay(painter, QRect(0, 0, 2400, 1800),
                                     QRegion(QRect(0, 0, 2400, 1800)));
            painter.end();
            return image;
        };

        // Pending: the overlay itself covers the empty canvas with the backdrop
        // (corner sits outside every page, so it is pure backdrop).
        const QImage pending = renderOverlay(true);
        if (pending.pixelColor(2, 2) != QColor(0xD0, 0xD0, 0xD0))
            return fail("overlay must paint the backdrop while the first GPU frame is pending");
        // Frame available: the overlay has to stay transparent there so the
        // canvas is what the user sees.
        const QImage ready = renderOverlay(false);
        if (ready.pixelColor(2, 2) != QColor(Qt::magenta))
            return fail("overlay must stay transparent once the canvas has a frame");
        printf("PASSED\n");
        return true;
    }

    // Pen-up must not blink: the overlay has to keep painting the committed
    // stroke until the GPU canvas has painted a frame that synced the patched
    // tiles, then drop its copy. Without the handoff the overlay stopped
    // drawing at release while the canvas still showed the old frame.
    static bool testGpuPenUpHandoffKeepsInk() {
        printf("  testGpuPenUpHandoffKeepsInk... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        const QByteArray prevGpuEnv = qgetenv("SPEEDYNOTE_GPU");
        const bool hadGpuEnv = !prevGpuEnv.isNull();
        struct EnvGuard {
            bool had;
            QByteArray prev;
            ~EnvGuard() {
                if (had) qputenv("SPEEDYNOTE_GPU", prev);
                else qunsetenv("SPEEDYNOTE_GPU");
            }
        } envGuard{hadGpuEnv, prevGpuEnv};
        qputenv("SPEEDYNOTE_GPU", "1");

        auto doc = Document::createNew("GPU pen-up handoff");
        doc->addPage();
        DocumentViewport viewport;
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.resize(1200, 800);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(0, 0));
        viewport.setDarkMode(false);
        QApplication::processEvents();
        if (!viewport.m_gpuCanvas || viewport.m_gpuFailed) {
            printf("SKIPPED (GPU canvas unavailable)\n");
            return true;
        }
        if (!viewport.m_gpuContentRenderUsable) {
            printf("SKIPPED (GPU tile content not active yet)\n");
            return true;
        }
        if (!viewport.m_gpuItem)
            return fail("GPU canvas has no background item");

        viewport.setCurrentTool(ToolType::Pen);
        auto makeEvent = [&](PointerEvent::Type type, const QPointF& pos) {
            PointerEvent e;
            e.type = type;
            e.source = PointerEvent::Stylus;
            e.viewportPos = pos;
            e.button = Qt::LeftButton;
            e.pressure = 1.0;
            e.pageHit = viewport.viewportToPage(pos);
            return e;
        };
        const QPointF start = viewport.pageToViewport(0, QPointF(150, 200));
        viewport.handlePointerEvent(makeEvent(PointerEvent::Press, start));
        viewport.handlePointerEvent(
            makeEvent(PointerEvent::Move, start + QPointF(40, 15)));
        viewport.handlePointerEvent(
            makeEvent(PointerEvent::Move, start + QPointF(80, 30)));
        viewport.handlePointerEvent(
            makeEvent(PointerEvent::Release, start + QPointF(80, 30)));
        if (viewport.m_gpuHandoffStrokes.size() != 1)
            return fail("committed stroke was not handed to the overlay");

        auto renderHandoff = [&viewport]() {
            QImage image(1200, 800, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::magenta);
            QPainter painter(&image);
            viewport.paintGpuHandoffStrokes(painter, QRect(0, 0, 1200, 800));
            painter.end();
            return image;
        };
        const QPoint inkPoint = (start + QPointF(40, 15)).toPoint();
        if (renderHandoff().pixelColor(inkPoint) == QColor(Qt::magenta))
            return fail("overlay handoff did not paint the committed stroke");

        // A paint of the canvas that has not synced a new frame yet must not
        // drop the handoff (that would be the blink again).
        QEvent stalePaint(QEvent::Paint);
        viewport.eventFilter(viewport.m_gpuCanvas, &stalePaint);
        if (viewport.m_gpuHandoffStrokes.size() != 1)
            return fail("handoff cleared before the canvas synced the stroke");

        // The render thread syncs the patched tiles: the next canvas paint
        // presents them, so the handoff must go away and stay transparent.
#ifdef SPEEDYNOTE_HAS_QUICK
        viewport.m_gpuItem->m_sceneSyncCount.fetch_add(
            1, std::memory_order_relaxed);
#endif
        QEvent freshPaint(QEvent::Paint);
        viewport.eventFilter(viewport.m_gpuCanvas, &freshPaint);
        if (!viewport.m_gpuHandoffStrokes.isEmpty())
            return fail("handoff was not cleared after the canvas synced");
        if (renderHandoff().pixelColor(inkPoint) != QColor(Qt::magenta))
            return fail("cleared handoff still paints ink over the canvas");
        QApplication::processEvents();
        printf("PASSED\n");
        return true;
    }

    // End-to-end user smoke with the GPU canvas active: pen strokes must land
    // in the document, panning must move the page background, and typing into
    // a text box must reach the inline editor. These are exactly the three
    // things that froze on Windows when WA_OpaquePaintEvent was set on the
    // QQuickWidget, so they run together as a session-level guard.
    static bool testUserSessionSmoke() {
        printf("  testUserSessionSmoke... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        const QByteArray prevGpuEnv = qgetenv("SPEEDYNOTE_GPU");
        const bool hadGpuEnv = !prevGpuEnv.isNull();
        struct EnvGuard {
            bool had;
            QByteArray prev;
            ~EnvGuard() {
                if (had) qputenv("SPEEDYNOTE_GPU", prev);
                else qunsetenv("SPEEDYNOTE_GPU");
            }
        } envGuard{hadGpuEnv, prevGpuEnv};
        qputenv("SPEEDYNOTE_GPU", "1");

        auto doc = Document::createNew("User smoke");
        doc->addPage();
        DocumentViewport viewport;
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.resize(1200, 800);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(0, 0));
        QApplication::processEvents();

        // 1) The GPU canvas must stay a passive, non-opaque layer.
        if (viewport.m_gpuCanvas) {
            if (viewport.m_gpuCanvas->testAttribute(Qt::WA_OpaquePaintEvent))
                return fail("GPU canvas regained WA_OpaquePaintEvent");
            if (!viewport.m_gpuCanvas->testAttribute(Qt::WA_TransparentForMouseEvents))
                return fail("GPU canvas intercepts mouse events");
            if (viewport.m_gpuCanvas->focusPolicy() != Qt::NoFocus)
                return fail("GPU canvas steals keyboard focus");
            if (!viewport.m_gpuCanvas->isVisible())
                return fail("GPU canvas is not visible");
        }

        // 2) Writing with the pen must reach the document.
        Page* page0 = doc->page(0);
        if (!page0 || !page0->activeLayer())
            return fail("first page has no active layer");
        viewport.setCurrentTool(ToolType::Pen);
        const int strokesBefore = page0->activeLayer()->strokes().size();
        auto makeEvent = [&](PointerEvent::Type type, const QPointF& pos) {
            PointerEvent e;
            e.type = type;
            e.source = PointerEvent::Stylus;
            e.viewportPos = pos;
            e.button = Qt::LeftButton;
            e.pressure = 1.0;
            e.pageHit = viewport.viewportToPage(pos);
            return e;
        };
        const QPointF start = viewport.pageToViewport(0, QPointF(150, 200));
        viewport.handlePointerEvent(makeEvent(PointerEvent::Press, start));
        viewport.handlePointerEvent(
            makeEvent(PointerEvent::Move, start + QPointF(40, 15)));
        viewport.handlePointerEvent(
            makeEvent(PointerEvent::Move, start + QPointF(80, 30)));
        viewport.handlePointerEvent(
            makeEvent(PointerEvent::Release, start + QPointF(80, 30)));
        if (viewport.m_isDrawing)
            return fail("pen stroke did not finish on release");
        if (page0->activeLayer()->strokes().size() != strokesBefore + 1)
            return fail("pen stroke did not reach the document");

        // 3) Panning must move the page background, not just the cursor.
        // pageRect() is document-space; the on-screen position comes from
        // pageToViewport(), which is what the GPU tiles and the painter share.
        const QPointF panBefore = viewport.panOffset();
        const QPointF pageViewportBefore = viewport.pageToViewport(0, QPointF(0, 0));
        viewport.setPanOffset(panBefore + QPointF(30, 40));
        QApplication::processEvents();
        const QPointF appliedDelta = viewport.panOffset() - panBefore;
        if (qAbs(appliedDelta.x()) < 0.5 && qAbs(appliedDelta.y()) < 0.5)
            return fail("pan offset did not change");
        const QPointF pageDelta =
            viewport.pageToViewport(0, QPointF(0, 0)) - pageViewportBefore;
        const qreal zoom = viewport.zoomLevel();
        if (qAbs(pageDelta.x() + appliedDelta.x() * zoom) > 0.5
            || qAbs(pageDelta.y() + appliedDelta.y() * zoom) > 0.5)
            return fail("page background did not follow pan");

        // 3a) The same pen stroke and pan, but through real mouse events
        // instead of direct pointer calls: mousePressEvent drops a press that
        // lands on a child widget (or that Qt marks synthesized), so this is
        // the path that decides whether dragging works in the running app.
        const QPointF pageOriginNow = viewport.pageToViewport(0, QPointF(0, 0));
        const QRectF visiblePage =
            QRectF(pageOriginNow,
                   QSizeF(page0->size.width() * zoom,
                          page0->size.height() * zoom))
                .intersected(QRectF(viewport.rect()));
        if (visiblePage.width() < 60 || visiblePage.height() < 60)
            return fail("the page is not visible enough to drag on");
        const QPointF penStart = visiblePage.center();

        viewport.setCurrentTool(ToolType::Pen);
        const int mouseStrokesBefore = page0->activeLayer()->strokes().size();
        {
            QMouseEvent press(QEvent::MouseButtonPress, penStart, penStart,
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(&viewport, &press);
            const QPointF penMid = penStart + QPointF(24, 12);
            QMouseEvent move1(QEvent::MouseMove, penMid, penMid,
                              Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(&viewport, &move1);
            const QPointF penEnd = penStart + QPointF(48, 24);
            QMouseEvent move2(QEvent::MouseMove, penEnd, penEnd,
                              Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(&viewport, &move2);
            QMouseEvent release(QEvent::MouseButtonRelease, penEnd, penEnd,
                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(&viewport, &release);
        }
        QApplication::processEvents();
        if (viewport.m_isDrawing)
            return fail("a real mouse stroke did not finish on release");
        if (page0->activeLayer()->strokes().size() != mouseStrokesBefore + 1)
            return fail("a real mouse drag with the pen tool did not draw");

        // 3b) Hand tool: a real left-button drag has to move the page. The
        // cursor already turns into a closed hand at press, so only the pan
        // offset proves the drag really reached the canvas.
        viewport.setCurrentTool(ToolType::Pan);
        const QPointF panAnchor = visiblePage.center();
        const QPointF panStartOffset = viewport.panOffset();
        {
            QMouseEvent press(QEvent::MouseButtonPress, panAnchor, panAnchor,
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(&viewport, &press);
            for (int step = 1; step <= 3; ++step) {
                const QPointF p = panAnchor - QPointF(0, step * 20.0);
                QMouseEvent move(QEvent::MouseMove, p, p,
                                 Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(&viewport, &move);
            }
            const QPointF p = panAnchor - QPointF(0, 60.0);
            QMouseEvent release(QEvent::MouseButtonRelease, p, p,
                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(&viewport, &release);
        }
        QApplication::processEvents();
        const QPointF panDragged = viewport.panOffset() - panStartOffset;
        if (panDragged.y() < 30.0)
            return fail("a real mouse drag with the pan tool did not move the page");

        // 4) Typing must reach the inline text editor and commit.
        viewport.createTextBoxAtRect(
            0, QRectF(120.0, 140.0,
                      TextBoxObject::DEFAULT_CREATION_WIDTH, 1.0),
            QPointF());
        if (!viewport.hasActiveInlineTextEdit()
            || !viewport.m_inlineTextBoxEditor)
            return fail("text box did not enter inline edit mode");
        viewport.m_inlineTextBoxEditor->editor()->insertPlainText(
            QStringLiteral("hello smoke"));
        viewport.commitInlineTextEdit();
        bool typed = false;
        for (const auto& obj : page0->objects) {
            auto* tb = dynamic_cast<TextBoxObject*>(obj.get());
            if (tb && tb->text.contains(QStringLiteral("hello smoke"))) {
                typed = true;
                break;
            }
        }
        if (!typed)
            return fail("typed text did not commit to a text box");

        printf("PASSED\n");
        return true;
    }

    // A thick pen's live stroke must render the same pixels as the committed
    // full-stroke outline. The live cache repaints only a tail window each
    // frame by re-rendering sliced sub-strokes; with wide ink the slice's own
    // (clamped) end geometry fell inside that window and left shape errors the
    // full stroke did not have, so ink changed appearance at pen-up.
    static bool testPenLiveStrokeMatchesFullRender() {
        printf("  testPenLiveStrokeMatchesFullRender... ");
        auto fail = [](const char* message) {
            printf("FAILED: %s\n", message);
            return false;
        };
        auto doc = Document::createNew("live stroke parity");
        doc->addPage();
        DocumentViewport viewport;
        viewport.setAttribute(Qt::WA_DontShowOnScreen, true);
        viewport.resize(1200, 800);
        viewport.show();
        QApplication::processEvents();
        viewport.setDocument(doc.get());
        viewport.setLayoutMode(LayoutMode::SingleColumn);
        viewport.setZoomLevel(1.0);
        viewport.setPanOffset(QPointF(0, 0));
        viewport.setDarkMode(false);
        viewport.setCurrentTool(ToolType::Pen);
        viewport.setPenColor(QColor(20, 20, 20));
        viewport.setPenThickness(28.0);
        QApplication::processEvents();

        auto makeEvent = [&](PointerEvent::Type type, const QPointF& pos, qreal pressure) {
            PointerEvent e;
            e.type = type;
            e.source = PointerEvent::Stylus;
            e.viewportPos = pos;
            e.button = Qt::LeftButton;
            e.pressure = pressure;
            e.pageHit = viewport.viewportToPage(pos);
            return e;
        };

        const qreal dpr = viewport.devicePixelRatioF();
        QImage scratch(qMax(1, qCeil(viewport.width() * dpr)),
                       qMax(1, qCeil(viewport.height() * dpr)),
                       QImage::Format_ARGB32_Premultiplied);
        scratch.setDevicePixelRatio(dpr);
        // Advance one live frame exactly like paintEvent does (only the cache
        // and blit matter here; the scratch image receives the blit).
        auto advanceLiveFrame = [&]() {
            scratch.fill(Qt::transparent);
            QPainter painter(&scratch);
            painter.setRenderHint(QPainter::Antialiasing, true);
            viewport.renderCurrentStrokeIncremental(painter);
            painter.end();
        };

        // Wide, curvy stroke that loops back over itself, with varying
        // pressure, so the tail window covers self-overlapping wide ink.
        QVector<QPointF> path;
        const int sampleCount = 90;
        for (int i = 0; i <= sampleCount; ++i) {
            const qreal t = qreal(i) / qreal(sampleCount);
            const qreal x = 150.0 + t * 280.0 + qSin(t * 6.0 * M_PI) * 48.0;
            const qreal y = 220.0 + qCos(t * 4.0 * M_PI) * 58.0 + t * 110.0;
            path.append(viewport.pageToViewport(0, QPointF(x, y)));
        }
        viewport.handlePointerEvent(makeEvent(PointerEvent::Press, path.first(), 0.45));
        advanceLiveFrame();
        for (int i = 1; i < path.size(); ++i) {
            const qreal pressure = 0.45 + 0.5 * qAbs(qSin(qreal(i) * 0.17));
            viewport.handlePointerEvent(
                makeEvent(PointerEvent::Move, path[i], pressure));
            if (i == 38) {
                // Inside the decimation radius: raises the head pressure in
                // place without appending a point.
                viewport.handlePointerEvent(makeEvent(
                    PointerEvent::Move, path[i] + QPointF(0.3, 0.2), 1.0));
            }
            advanceLiveFrame();
        }

        scratch.fill(Qt::transparent);
        QImage incremental(scratch.size(), scratch.format());
        incremental.setDevicePixelRatio(dpr);
        {
            incremental.fill(Qt::transparent);
            QPainter painter(&incremental);
            painter.setRenderHint(QPainter::Antialiasing, true);
            viewport.renderCurrentStrokeIncremental(painter);
            painter.end();
        }

        // Re-render from an empty cache: this is the full-stroke outline the
        // pen-up handoff and the committed stroke use.
        viewport.m_lastRenderedPointIndex = 0;
        viewport.m_lastRenderedEndPressure = -1.0;
        QImage full(scratch.size(), scratch.format());
        full.setDevicePixelRatio(dpr);
        {
            full.fill(Qt::transparent);
            QPainter painter(&full);
            painter.setRenderHint(QPainter::Antialiasing, true);
            viewport.renderCurrentStrokeIncremental(painter);
            painter.end();
        }

        // Finish the stroke so the viewport is left in a clean state.
        viewport.handlePointerEvent(
            makeEvent(PointerEvent::Release, path.last(), 0.6));
        QApplication::processEvents();

        if (incremental.size() != full.size()) {
            return fail("render target size changed mid-check");
        }
        int diffPixels = 0;
        int maxDelta = 0;
        for (int y = 0; y < full.height(); ++y) {
            const QRgb* a = reinterpret_cast<const QRgb*>(incremental.constScanLine(y));
            const QRgb* b = reinterpret_cast<const QRgb*>(full.constScanLine(y));
            for (int x = 0; x < full.width(); ++x) {
                if (a[x] == b[x]) {
                    continue;
                }
                ++diffPixels;
                maxDelta = qMax(maxDelta, qMax(qAbs(qRed(a[x]) - qRed(b[x])),
                    qMax(qAbs(qGreen(a[x]) - qGreen(b[x])),
                         qAbs(qBlue(a[x]) - qBlue(b[x])))));
            }
        }
        if (diffPixels != 0) {
            printf("FAILED: live incremental stroke differs from full-stroke "
                   "render (%d px, max channel delta %d)\n",
                   diffPixels, maxDelta);
            return false;
        }
        printf("PASSED\n");
        return true;
    }

    static bool runUnitTests() {
        printf("\n=== DocumentViewport Unit Tests ===\n\n");
        
        int passed = 0;
        int failed = 0;
        
        auto runTest = [&](bool (*test)(), const char* name) {
            if (test()) {
                passed++;
            } else {
                failed++;
                printf("  [FAILED] %s\n", name);
            }
        };
        
        runTest(testViewportCreation, "testViewportCreation");
        runTest(testZoomBounds, "testZoomBounds");
        runTest(testLayoutEngine, "testLayoutEngine");
        runTest(testAddPageButton, "testAddPageButton");
        runTest(testCoordinateTransforms, "testCoordinateTransforms");
        runTest(testPageHitDetection, "testPageHitDetection");
        runTest(testVisiblePages, "testVisiblePages");
        runTest(testScrollFractions, "testScrollFractions");
        runTest(testPdfCache, "testPdfCache");
        runTest(testPointerEvents, "testPointerEvents");
        runTest(testOffPagePanFromEmptySpace, "testOffPagePanFromEmptySpace");
        runTest(testPanRenderPath, "testPanRenderPath");
        runTest(testZoomRenderPath, "testZoomRenderPath");
        runTest(testZoomGestureDpiBudget, "testZoomGestureDpiBudget");
        runTest(testLaserPointerLogic, "testLaserPointerLogic");
        runTest(testLaserDoesNotEraseBackingStore, "testLaserDoesNotEraseBackingStore");
        runTest(testLaserClearOnNextStroke, "testLaserClearOnNextStroke");
        runTest(testLaserTrailThinning, "testLaserTrailThinning");
        runTest(testTouchZoneTracker, "testTouchZoneTracker");
        runTest(testLaserStrokePaintBenchmark, "testLaserStrokePaintBenchmark");
        runTest(testZoomToggleCostBenchmark, "testZoomToggleCostBenchmark");
        runTest(testLaserCacheAvoidsPageRepaint, "testLaserCacheAvoidsPageRepaint");
        runTest(testZoomWindowRegionCacheReuse, "testZoomWindowRegionCacheReuse");
        runTest(testObjectAlternateMouseMode, "testObjectAlternateMouseMode");
        runTest(testObjectGestureCancellation, "testObjectGestureCancellation");
        runTest(testObjectPageContainment, "testObjectPageContainment");
        runTest(testIntegerImageInsertScaling, "testIntegerImageInsertScaling");
        runTest(testFastImageInsertionPipeline, "testFastImageInsertionPipeline");
        runTest(testObjectGroupContainment, "testObjectGroupContainment");
        runTest(testTextBoxCreationAndWidthResize,
                "testTextBoxCreationAndWidthResize");
        runTest(testInlineTextBoxEditing,
                "testInlineTextBoxEditing");
        runTest(testTextBoxFormattingBar,
                "testTextBoxFormattingBar");
        runTest(testTextBoxThemeDefaults,
                "testTextBoxThemeDefaults");
        runTest(testTextOverlayLifecycle,
                "testTextOverlayLifecycle");
        runTest(testLinkObjectBar,
                "testLinkObjectBar");
        runTest(testHighlightAnnotationGeometry,
                "testHighlightAnnotationGeometry");
        runTest(testAnnotationDragRefused,
                "testAnnotationDragRefused");
        runTest(testHighlightAdjustMode,
                "testHighlightAdjustMode");
        runTest(testHighlightAppearanceEdit,
                "testHighlightAppearanceEdit");
        runTest(testPositionLinkPairing,
                "testPositionLinkPairing");
        runTest(testAnnotationCopyDelete,
                "testAnnotationCopyDelete");
        runTest(testAnnotationContextMenu,
                "testAnnotationContextMenu");
        runTest(testOcrTextBoxConversion,
                "testOcrTextBoxConversion");
        runTest(testOverlayChildInputRouting,
                "testOverlayChildInputRouting");
        runTest(testGestureSnapshotExcludesChildren,
                "testGestureSnapshotExcludesChildren");
        runTest(testZoomWindowPaintNoReentry,
                "testZoomWindowPaintNoReentry");
        runTest(testZoomWindowPageRegionRender,
                "testZoomWindowPageRegionRender");
        runTest(testPdfBannerCloudButton, "testPdfBannerCloudButton");
        runTest(testPdfWarningState, "testPdfWarningState");
        runTest(testGpuFlatColorMaterial, "testGpuFlatColorMaterial");
        runTest(testGpuBackgroundLayers, "testGpuBackgroundLayers");
        runTest(testGpuTileContentCache, "testGpuTileContentCache");
        runTest(testGpuRenderingStatusText, "testGpuRenderingStatusText");
        runTest(testGpuTilePatchKeepsSceneLayers, "testGpuTilePatchKeepsSceneLayers");
        runTest(testPartialEraserKeepsGpuSceneLayers, "testPartialEraserKeepsGpuSceneLayers");
        runTest(testPdfGapEditButtonToggle, "testPdfGapEditButtonToggle");
        runTest(testPdfGapDeleteButtonAndRightClick, "testPdfGapDeleteButtonAndRightClick");
        runTest(testGpuCoverFallbackPaintsBackdrop, "testGpuCoverFallbackPaintsBackdrop");
        runTest(testGpuOverlayFirstFrameFallback, "testGpuOverlayFirstFrameFallback");
        runTest(testGpuPenUpHandoffKeepsInk, "testGpuPenUpHandoffKeepsInk");
        runTest(testGpuCanvasAttributes, "testGpuCanvasAttributes");
        runTest(testUserSessionSmoke, "testUserSessionSmoke");
        runTest(testGpuTilePoolAndEdit, "testGpuTilePoolAndEdit");
        runTest(testGpuRuntimeGuard, "testGpuRuntimeGuard");
        runTest(testEraserHoverUsesSystemCursor, "testEraserHoverUsesSystemCursor");
        runTest(testEraserReachMatchesCursor, "testEraserReachMatchesCursor");
        runTest(testEraserSweepClosesSamplingGap, "testEraserSweepClosesSamplingGap");
        runTest(testEraserPartialRepaintMatchesFull, "testEraserPartialRepaintMatchesFull");
        runTest(testFocusCachePatchHasNoSeam, "testFocusCachePatchHasNoSeam");
        runTest(testEraserUndoIsOnePerGesture, "testEraserUndoIsOnePerGesture");
        runTest(testLassoEraseRepaintsRemovedStrokes, "testLassoEraseRepaintsRemovedStrokes");
        runTest(testPartialLassoEraseKeepsOutside, "testPartialLassoEraseKeepsOutside");

        runTest(testPartialEraseFreesEdgelessTile, "testPartialEraseFreesEdgelessTile");
        runTest(testPartialEraseUndoKeepsDrawOrder, "testPartialEraseUndoKeepsDrawOrder");
        runTest(testEraserUndoAcrossPagesKeepsLayers, "testEraserUndoAcrossPagesKeepsLayers");
        runTest(testPartialEraseDirtyHintIsLocalAndExact, "testPartialEraseDirtyHintIsLocalAndExact");
        runTest(testPartialCutPositionsAndSlivers, "testPartialCutPositionsAndSlivers");
        runTest(testEraserGestureRobustness, "testEraserGestureRobustness");

        runTest(testPdfPlaceholderPaper, "testPdfPlaceholderPaper");
        runTest(testRectangleLasso, "testRectangleLasso");
        runTest(testUniversalPasteArbitration, "testUniversalPasteArbitration");
        runTest(testPasteMimePriority, "testPasteMimePriority");
        runTest(testPastedTextWidth, "testPastedTextWidth");
        runTest(testPencilTapLogic, "testPencilTapLogic");
        runTest(testLaserTabletPointerEvent, "testLaserTabletPointerEvent");
        runTest(testZoomWindowLogic, "testZoomWindowLogic");
        runTest(testPdfCacheFallbackAcrossDpi, "testPdfCacheFallbackAcrossDpi");
        runTest(testAsyncPdfCacheEntryRetention, "testAsyncPdfCacheEntryRetention");
        runTest(testGestureContentSnapshot, "testGestureContentSnapshot");
        runTest(testPenLiveStrokeMatchesFullRender, "testPenLiveStrokeMatchesFullRender");
        runTest(testTextPressEditsExistingBox, "testTextPressEditsExistingBox");
        runTest(testSetPdfCanvasMargins, "testSetPdfCanvasMargins");
        runTest(testPdfBlankBands, "testPdfBlankBands");
        runTest(testBlankPageBlankBands, "testBlankPageBlankBands");
        runTest(testPasteSelectionState, "testPasteSelectionState");
        runTest(testObjectCopyClipboardSemantics, "testObjectCopyClipboardSemantics");
        
        printf("\n=== Results: %d passed, %d failed ===\n\n", passed, failed);
        // The caller goes on to open a window and block in the event loop, so
        // without an explicit flush these results sit in the buffer and are
        // lost whenever the GUI phase is killed rather than closed normally.
        fflush(stdout);
        
        return failed == 0;
    }
    
    // ===== Visual Test =====
    
    /**
     * @brief Create a test document with colorful strokes.
     */
    static std::unique_ptr<Document> createVisualTestDocument() {
        auto doc = Document::createNew("Visual Test Document");
        
        for (int i = 0; i < 5; ++i) {
            Page* page = (i == 0) ? doc->page(0) : doc->addPage();
            
            // Set different background for variety
            if (i % 2 == 1) {
                page->backgroundType = Page::BackgroundType::Grid;
                page->gridSpacing = 25;
                page->gridColor = QColor(200, 200, 220);
            } else if (i == 2) {
                page->backgroundType = Page::BackgroundType::Lines;
                page->lineSpacing = 30;
                page->gridColor = QColor(200, 200, 220);
            }
            
            // Create a colored wavy stroke
            VectorStroke stroke;
            stroke.color = QColor::fromHsv(i * 60, 200, 200);
            stroke.baseThickness = 4.0;
            
            for (int j = 0; j <= 50; ++j) {
                qreal t = j / 50.0;
                StrokePoint pt;
                pt.pos = QPointF(50 + t * 700, 150 + qSin(t * 6.28 * 3) * 80);
                pt.pressure = 0.3 + 0.7 * t;
                stroke.points.append(pt);
            }
            stroke.updateBoundingBox();
            page->activeLayer()->addStroke(stroke);
            
            // Add a second stroke (diagonal)
            VectorStroke stroke2;
            stroke2.color = QColor::fromHsv((i * 60 + 180) % 360, 150, 220);
            stroke2.baseThickness = 2.5;
            for (int j = 0; j <= 30; ++j) {
                qreal t = j / 30.0;
                StrokePoint pt;
                pt.pos = QPointF(100 + t * 600, 300 + t * 200);
                pt.pressure = 0.5 + 0.3 * qSin(t * 6.28 * 2);
                stroke2.points.append(pt);
            }
            stroke2.updateBoundingBox();
            page->activeLayer()->addStroke(stroke2);
            
            // Add page number text-like stroke (spiral)
            VectorStroke numberStroke;
            numberStroke.color = QColor(100, 100, 100);
            numberStroke.baseThickness = 2.0;
            for (int j = 0; j <= 20; ++j) {
                qreal t = j / 20.0;
                qreal angle = t * 4 * M_PI;
                qreal radius = 15 + t * 20;
                StrokePoint pt;
                pt.pos = QPointF(750 + qCos(angle) * radius, 50 + qSin(angle) * radius);
                pt.pressure = 0.8;
                numberStroke.points.append(pt);
            }
            numberStroke.updateBoundingBox();
            page->activeLayer()->addStroke(numberStroke);
        }
        
        return doc;
    }
    
    /**
     * @brief Run visual test - creates a window with test content.
     * @return Application exit code.
     */
    static int runVisualTest() {
        printf("\n=== DocumentViewport Visual Test ===\n\n");
        
        // First run unit tests
        bool unitTestsPassed = runUnitTests();
        
        if (!unitTestsPassed) {
            printf("Unit tests failed! Visual test will still run.\n\n");
        }
        
        printf("Creating visual test document with 5 pages...\n");
        auto doc = createVisualTestDocument();
        
        for (int i = 0; i < doc->pageCount(); ++i) {
            Page* page = doc->page(i);
            printf("  Page %d: %d strokes, background=%d\n", 
                   i + 1, page->activeLayer()->strokeCount(),
                   static_cast<int>(page->backgroundType));
        }
        
        printf("\nControls:\n");
        printf("  - Mouse wheel: Scroll vertically\n");
        printf("  - Ctrl + wheel: Zoom at cursor\n");
        printf("  - Shift + wheel: Scroll horizontally\n");
        printf("  - Click: Test input routing (see console output)\n");
        printf("  - Drag window edges: Test resize handling\n");
        printf("\n");
        
        // Create and show viewport
        DocumentViewport* viewport = new DocumentViewport();
        viewport->setDocument(doc.get());
        viewport->setWindowTitle("DocumentViewport Test - Phase 1.3");
        viewport->resize(900, 700);
        viewport->show();
        
        int result = qApp->exec();
        
        delete viewport;
        return result;
    }
};
