#include "NotebookExporter.h"
#include "../core/Document.h"

#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QVector>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDebug>

#include <cstdio>
#include <thread>
#include <vector>

// miniz - cross-platform ZIP library (MIT license)
#include "miniz.h"

namespace {
// Files that are already compressed gain nothing from deflate; storing them
// verbatim avoids a full recompression pass on every export.
bool isAlreadyCompressed(const QString& suffixLower)
{
    return suffixLower == QLatin1String("png")
        || suffixLower == QLatin1String("jpg")
        || suffixLower == QLatin1String("jpeg")
        || suffixLower == QLatin1String("webp")
        || suffixLower == QLatin1String("gif")
        || suffixLower == QLatin1String("pdf")
        || suffixLower == QLatin1String("zip")
        || suffixLower == QLatin1String("gz")
        || suffixLower == QLatin1String("snbx");
}

struct SnbxExportDiag {
    bool enabled = false;
    quint64 readNs = 0;
    quint64 packNs = 0;
    quint64 addNs = 0;
    qint64 inputBytes = 0;
    int storedFiles = 0;
    int deflatedFiles = 0;
};
} // namespace

// ============================================================================
// NotebookExporter Implementation
// ============================================================================

NotebookExporter::ExportResult NotebookExporter::exportPackage(
    Document* doc, 
    const ExportOptions& options)
{
    ExportResult result;
    
    // Validate inputs
    if (!doc) {
        result.errorMessage = QObject::tr("No document to export");
        return result;
    }
    
    if (options.destPath.isEmpty()) {
        result.errorMessage = QObject::tr("No destination path specified");
        return result;
    }
    
    QString bundlePath = doc->bundlePath();
    if (bundlePath.isEmpty()) {
        result.errorMessage = QObject::tr("Document must be saved before exporting");
        return result;
    }
    
    QDir bundleDir(bundlePath);
    if (!bundleDir.exists()) {
        result.errorMessage = QObject::tr("Document bundle not found: %1").arg(bundlePath);
        return result;
    }
    
    // Get the notebook name from the bundle folder name
    QString notebookName = bundleDir.dirName();
    if (!notebookName.endsWith(".snb")) {
        notebookName += ".snb";
    }
    #ifdef SPEEDYNOTE_DEBUG
    qDebug() << "NotebookExporter: Exporting" << notebookName 
             << "to" << options.destPath
             << "(includePdf:" << options.includePdf << ")";
    #endif
    // Create parent directory for destination if needed
    QFileInfo destInfo(options.destPath);
    QDir destDir = destInfo.absoluteDir();
    if (!destDir.exists() && !destDir.mkpath(".")) {
        result.errorMessage = QObject::tr("Failed to create destination directory: %1")
                                .arg(destDir.absolutePath());
        return result;
    }
    
    // Remove existing file if present
    if (QFile::exists(options.destPath)) {
        if (!QFile::remove(options.destPath)) {
            result.errorMessage = QObject::tr("Failed to remove existing file: %1")
                                    .arg(options.destPath);
            return result;
        }
    }
    
    // Initialize miniz ZIP writer
    mz_zip_archive zipArchive;
    memset(&zipArchive, 0, sizeof(zipArchive));
    
    QByteArray destPathUtf8 = options.destPath.toUtf8();
    if (!mz_zip_writer_init_file(&zipArchive, destPathUtf8.constData(), 0)) {
        result.errorMessage = QObject::tr("Failed to create ZIP file: %1")
                                .arg(options.destPath);
        return result;
    }
    
    // Helper lambda to clean up on error
    auto cleanupOnError = [&]() {
        mz_zip_writer_end(&zipArchive);
        QFile::remove(options.destPath);
    };

    SnbxExportDiag diag;
    diag.enabled = qEnvironmentVariableIsSet("SPEEDYNOTE_BENCH_DIAG");
    QElapsedTimer exportTimer;
    if (diag.enabled) exportTimer.start();

    // Every archive member is read into memory first, compressed in parallel,
    // then added to the ZIP in directory-iteration order. Page JSON files are
    // independent, so deflating them on worker threads keeps the archive byte
    // layout (and thus the package size) identical to serial compression while
    // cutting the heavy export's compression wall time.
    struct SnbxEntry {
        QByteArray zipName;     // UTF-8 archive path
        QByteArray data;        // raw bytes in, raw deflate stream once compressed
        QString displayPath;    // source path for failure warnings
        qint64 rawSize = 0;     // uncompressed size (valid when compressed)
        quint32 crc = 0;        // uncompressed CRC-32 (valid when compressed)
        bool storeRaw = false;  // add verbatim (already-compressed or incompressible)
        bool compressed = false;
        bool isEmbeddedPdf = false;
        bool requiredDocJson = false;
    };
    std::vector<SnbxEntry> entries;

    // ===== Step 1: Collect all files from the .snb bundle =====

    // Iterate through all files in the bundle
    QDirIterator it(bundlePath, QDir::Files | QDir::NoDotAndDotDot, 
                    QDirIterator::Subdirectories);
    
    QString pdfFileName;
    QString embeddedPdfPath;
    
    while (it.hasNext()) {
        QString filePath = it.next();
        QString relativePath = bundleDir.relativeFilePath(filePath);
        QString zipEntryPath = notebookName + "/" + relativePath;
        QByteArray zipEntryPathUtf8 = zipEntryPath.toUtf8();
        
        // Special handling for document.json if we're embedding PDF
        if (options.includePdf && relativePath == "document.json" && !doc->pdfPath().isEmpty()) {
            // Read the original document.json
            QFile jsonFile(filePath);
            if (!jsonFile.open(QIODevice::ReadOnly)) {
                result.errorMessage = QObject::tr("Failed to read document.json");
                cleanupOnError();
                return result;
            }
            
            QJsonDocument jsonDoc = QJsonDocument::fromJson(jsonFile.readAll());
            jsonFile.close();
            
            if (!jsonDoc.isObject()) {
                result.errorMessage = QObject::tr("Invalid document.json format");
                cleanupOnError();
                return result;
            }
            
            // Modify the JSON to add embedded PDF relative path
            QJsonObject root = jsonDoc.object();
            
            // Get the PDF filename
            QFileInfo pdfInfo(doc->pdfPath());
            pdfFileName = pdfInfo.fileName();
            embeddedPdfPath = "../embedded/" + pdfFileName;
            
            // Add the embedded PDF relative path
            root["pdf_relative_path"] = embeddedPdfPath;
            
            // Write modified JSON to ZIP
            QJsonDocument modifiedDoc(root);
            QByteArray modifiedJson = modifiedDoc.toJson(QJsonDocument::Indented);
            
            SnbxEntry entry;
            entry.zipName = zipEntryPathUtf8;
            entry.data = modifiedJson;
            entry.displayPath = filePath;
            entry.requiredDocJson = true;
            entries.push_back(std::move(entry));
            
            #ifdef SPEEDYNOTE_DEBUG
            qDebug() << "NotebookExporter: Modified document.json with embedded PDF path:" 
                     << embeddedPdfPath;
            #endif
        } else {
            // Regular file - read it now, compress after collection
            QFile file(filePath);
            if (!file.open(QIODevice::ReadOnly)) {
                qWarning() << "NotebookExporter: Failed to read file:" << filePath;
                continue; // Skip this file but continue
            }
            
            QElapsedTimer stepTimer;
            if (diag.enabled) stepTimer.start();
            QByteArray fileContent = file.readAll();
            file.close();
            if (diag.enabled) {
                diag.readNs += stepTimer.nsecsElapsed();
                diag.inputBytes += fileContent.size();
            }

            // JSON pages compress well; images/PDFs are already deflated, so
            // storing them verbatim saves a full recompression pass.
            SnbxEntry entry;
            entry.zipName = zipEntryPathUtf8;
            entry.data = std::move(fileContent);
            entry.displayPath = filePath;
            entry.storeRaw = isAlreadyCompressed(
                QFileInfo(filePath).suffix().toLower());
            entries.push_back(std::move(entry));
        }
    }
    
    // ===== Step 2: Add embedded PDF if requested =====
    
    if (options.includePdf && !doc->pdfPath().isEmpty()) {
        QString pdfPath = doc->pdfPath();
        
        if (QFile::exists(pdfPath)) {
            QFile pdfFile(pdfPath);
            if (pdfFile.open(QIODevice::ReadOnly)) {
                QByteArray pdfContent = pdfFile.readAll();
                pdfFile.close();
                
                // PDFs are already compressed, so store them verbatim.
                SnbxEntry entry;
                entry.zipName = ("embedded/" + QFileInfo(pdfPath).fileName()).toUtf8();
                entry.data = std::move(pdfContent);
                entry.displayPath = pdfPath;
                entry.storeRaw = true;
                entry.isEmbeddedPdf = true;
                entries.push_back(std::move(entry));
                #ifdef SPEEDYNOTE_DEBUG
                qDebug() << "NotebookExporter: Embedded PDF:" << pdfPath
                         << "(" << entries.back().data.size() << "bytes)";
                #endif
            } else {
                qWarning() << "NotebookExporter: Failed to read PDF for embedding:" << pdfPath;
                // Continue without PDF - not a fatal error
            }
        } else {
            qWarning() << "NotebookExporter: PDF file not found for embedding:" << pdfPath;
            // Continue without PDF - not a fatal error
        }
    }
    
    // ===== Step 3: Deflate compressible members in parallel =====
    {
        QElapsedTimer packTimer;
        if (diag.enabled) packTimer.start();

        auto compressEntry = [](SnbxEntry& e) {
            if (e.storeRaw || e.data.size() <= 3) return;
            const size_t rawLen = size_t(e.data.size());
            // Same tdefl parameters that mz_zip_writer_add_mem() uses internally
            // (level 6, raw deflate window), so archive bytes stay identical.
            const int flags = tdefl_create_comp_flags_from_zip_params(
                MZ_DEFAULT_LEVEL, -15, MZ_DEFAULT_STRATEGY);
            size_t outLen = 0;
            void* out = tdefl_compress_mem_to_heap(e.data.constData(), rawLen,
                                                   &outLen, flags);
            if (!out) return;  // fall back to miniz's own compression
            if (outLen < rawLen) {
                const quint32 crc = quint32(mz_crc32(
                    MZ_CRC32_INIT,
                    reinterpret_cast<const unsigned char*>(e.data.constData()),
                    rawLen));
                e.data = QByteArray(static_cast<const char*>(out),
                                    qsizetype(outLen));
                e.rawSize = qint64(rawLen);
                e.crc = crc;
                e.compressed = true;
            } else {
                // Deflate would grow the member: store it as-is instead.
                e.storeRaw = true;
            }
            mz_free(out);
        };

        QVector<int> jobs;
        jobs.reserve(int(entries.size()));
        for (int i = 0; i < int(entries.size()); ++i) {
            if (!entries[size_t(i)].storeRaw && entries[size_t(i)].data.size() > 3) {
                jobs.append(i);
            }
        }
        if (!jobs.isEmpty()) {
            const int maxThreads = qBound(1, int(std::thread::hardware_concurrency()), 4);
            const int threads = qMin(maxThreads, int(jobs.size()));
            auto runSlice = [&entries, &jobs, threads, &compressEntry](int tid) {
                for (int k = tid; k < jobs.size(); k += threads) {
                    compressEntry(entries[size_t(jobs[k])]);
                }
            };
            if (threads <= 1) {
                runSlice(0);
            } else {
                std::vector<std::thread> workers;
                workers.reserve(size_t(threads - 1));
                int started = 1;
                try {
                    for (; started < threads; ++started) {
                        workers.emplace_back(runSlice, started);
                    }
                } catch (...) {
                    // Thread creation failed: finish remaining slices inline.
                }
                runSlice(0);
                for (std::thread& worker : workers) worker.join();
            }
        }
        if (diag.enabled) diag.packNs += packTimer.nsecsElapsed();
    }

    // ===== Step 4: Write members into the ZIP archive in order =====
    for (SnbxEntry& entry : entries) {
        QElapsedTimer stepTimer;
        if (diag.enabled) {
            stepTimer.start();
            if (entry.compressed) ++diag.deflatedFiles; else ++diag.storedFiles;
        }
        bool added = false;
        if (entry.compressed) {
            added = mz_zip_writer_add_mem_ex(
                &zipArchive, entry.zipName.constData(),
                entry.data.constData(), size_t(entry.data.size()),
                nullptr, 0, MZ_ZIP_FLAG_COMPRESSED_DATA,
                mz_uint64(entry.rawSize), entry.crc);
        } else {
            added = mz_zip_writer_add_mem(
                &zipArchive, entry.zipName.constData(),
                entry.data.constData(), size_t(entry.data.size()),
                entry.storeRaw ? MZ_NO_COMPRESSION : MZ_DEFAULT_COMPRESSION);
        }
        if (diag.enabled) diag.addNs += stepTimer.nsecsElapsed();
        if (!added) {
            if (entry.requiredDocJson) {
                result.errorMessage = QObject::tr("Failed to add document.json to archive");
                cleanupOnError();
                return result;
            }
            if (entry.isEmbeddedPdf) {
                qWarning() << "NotebookExporter: Failed to add PDF to archive:"
                           << entry.displayPath;
                // Continue without PDF - not a fatal error
            } else {
                qWarning() << "NotebookExporter: Failed to add file to archive:"
                           << entry.displayPath;
                // Continue - not fatal for non-essential files
            }
        }
    }
    
    // Finalize and close the ZIP archive
    if (!mz_zip_writer_finalize_archive(&zipArchive)) {
        result.errorMessage = QObject::tr("Failed to finalize ZIP archive");
        cleanupOnError();
        return result;
    }
    
    mz_zip_writer_end(&zipArchive);
    
    // Verify the export
    QFileInfo exportedFile(options.destPath);
    if (!exportedFile.exists()) {
        result.errorMessage = QObject::tr("Export failed - file was not created");
        return result;
    }
    
    // Success!
    result.success = true;
    result.exportedPath = options.destPath;
    result.fileSize = exportedFile.size();
    if (diag.enabled) {
        fprintf(stderr,
                "[BENCH][snbx-diag] input=%.1fKB output=%.1fKB stored=%d deflated=%d "
                "read=%.1f pack=%.1f add=%.1f total=%.1f\n",
                double(diag.inputBytes) / 1024.0, double(result.fileSize) / 1024.0,
                diag.storedFiles, diag.deflatedFiles,
                double(diag.readNs) / 1e6, double(diag.packNs) / 1e6,
                double(diag.addNs) / 1e6,
                double(exportTimer.nsecsElapsed()) / 1e6);
    }
    
    #ifdef SPEEDYNOTE_DEBUG
    qDebug() << "NotebookExporter: Export successful!" 
             << "Size:" << result.fileSize << "bytes"
             << "Path:" << result.exportedPath;
    #endif
    return result;
}

qint64 NotebookExporter::estimatePdfSize(Document* doc)
{
    if (!doc) {
        return 0;
    }
    
    QString pdfPath = doc->pdfPath();
    if (pdfPath.isEmpty()) {
        return 0;
    }
    
    QFileInfo pdfInfo(pdfPath);
    if (!pdfInfo.exists()) {
        return 0;
    }
    
    return pdfInfo.size();
}

