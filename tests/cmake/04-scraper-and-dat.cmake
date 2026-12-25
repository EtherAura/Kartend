# Auto-split fragment of the former tests/CMakeLists.txt monolith
# (Kartend-n1hpy.8). include()'d from tests/CMakeLists.txt in order, so it
# runs in the tests/ directory scope: SOURCES paths stay relative to tests/,
# and the kartend_add_test helper + shared vars defined earlier are in scope.
# Do not add_subdirectory() this file — it is an include() fragment.

# ScrapeJobGrouping tests (shell-parent scrape routing — Kartend-7dng)
kartend_add_test(NAME ScrapeJobGrouping
  SOURCES modules/scraper/test_scrapejobgrouping.cpp
  LINK kartend_ui kartend_input kartend_data kartend_chrome kartend_api kartend_utils
)

# EntityJobBuilder tests (entity queue rules shared by the scraper dialog and
# the silent creation-time fetch — Kartend-ud6q2)
kartend_add_test(NAME EntityJobBuilder
  SOURCES modules/scraper/test_entityjobbuilder.cpp
  LINK kartend_data kartend_api kartend_utils
)

# ConfigValidation tests (schema + cross-collection diagnostics)
kartend_add_test(NAME ConfigValidation
  SOURCES utils/fs/test_configvalidation.cpp
  LINK kartend_utils
)

# KeyboardManager tests (static selection helpers)
# Only the selection-helper TU is linked; it has no dependencies on
# ScrollManager / InteractionStateHolder / etc., keeping the test isolated.
kartend_add_test(NAME KeyboardManager
  SOURCES modules/keyboard/test_keyboardmanager.cpp
  LINK kartend_input kartend_data kartend_chrome kartend_api kartend_utils
)

# NavigationStackManager tests (header-only data class powering NavigationManager)
kartend_add_test(NAME NavigationStackManager
  SOURCES modules/navigation/test_navigationstackmanager.cpp
  LINK kartend_input kartend_data kartend_chrome kartend_api kartend_utils
)

# DbMigrations tests (real sqlite, no UI; kartend_data for the shared
# MigratedDb fixture's production bootstrap in the reopen test)
kartend_add_test(NAME DbMigrations
  SOURCES utils/db/test_dbmigrations.cpp
  LINK kartend_data kartend_api kartend_utils
)

# FileHashCache tests (schema v16, in-memory sqlite)
kartend_add_test(NAME FileHashCache
  SOURCES utils/db/test_filehashcache.cpp
  LINK kartend_utils
)

# DatAuditProfile CRUD tests (schema v17, in-memory sqlite)
kartend_add_test(NAME DatAuditProfile
  SOURCES utils/db/test_datauditprofile.cpp
  LINK kartend_utils
)

# DatLibraryState tests (dismissal persistence, Kartend-m6qsb.5)
kartend_add_test(NAME DatLibraryState
  SOURCES utils/db/test_datlibrarystate.cpp
  LINK kartend_utils
)

# ItemMetadata storage round-trip tests
kartend_add_test(NAME ItemMetadata
  SOURCES utils/db/test_itemmetadata.cpp
  LINK kartend_utils
)

# Kartend-445su: EntityMetadata storage round-trip tests — the entity_metadata
# table's first producer/reader pair. Covers the upsert key triple, the
# empty-but-keyed miss shape, and loadForCollection's collection-over-platform
# preference the details pane's summary card relies on.
kartend_add_test(NAME EntityMetadata
  SOURCES utils/db/test_entitymetadata.cpp
  LINK kartend_utils
)

# Per-item LRU cache (in-memory; no DB required)
kartend_add_test(NAME ItemMetadataCache
  SOURCES utils/db/test_itemmetadatacache.cpp
  LINK kartend_utils
)

# ItemArtwork storage + standard-type resolution tests
kartend_add_test(NAME ItemArtwork
  SOURCES utils/db/test_itemartwork.cpp
  LINK kartend_utils
)

# ScrapeNotFoundStore row helper tests (schema v30, real on-disk sqlite via
# the MigratedDb fixture, which needs kartend_data for the production bootstrap)
kartend_add_test(NAME ScrapeNotFoundStore
  SOURCES utils/db/test_scrapenotfound.cpp
  LINK kartend_data kartend_api kartend_utils
)

# ScreenScraper not-found stamps recorded by the production batch path
# (BatchScrapeRunner → ScreenScraperProvider → ScrapeWriteWorker) into a real,
# migrated on-disk media.db; local canned replies via the ProviderBase fetch
# seam, no network (Kartend-bb8df)
kartend_add_test(NAME ScrapeNotFoundPersistence
  SOURCES modules/scraper/test_scrapenotfoundpersistence.cpp
  LINK kartend_data kartend_api kartend_utils
)

# Pure decision whether a stored not-found stamp suppresses a provider lookup
# (Scraper::shouldSuppressNotFoundLookup): mode, run scope, retry window
# boundaries, lookup key and timestamp edge cases. No DB, no network
# (Kartend-bb8df)
kartend_add_test(NAME ScrapeNotFoundSkip
  SOURCES modules/scraper/test_scrapenotfoundskip.cpp
  LINK kartend_data kartend_api kartend_utils
)

# Scrape persistence tests
# Compiles the SUT plus itemartwork.cpp (for isStandardType) and the
# inline MockDatabaseManager from tests/integration/mocks. No DB / no
# network — pure file IO + capturing-mock IDatabaseManager.
kartend_add_test(NAME ScrapePersistence
  SOURCES modules/scraper/test_scrapepersistence.cpp
          integration/mocks/mockdatabasemanager.h
  LINK kartend_data kartend_api kartend_utils
)
target_include_directories(test_scrapepersistence PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/integration/mocks)

# Direct (worker-thread) scrape persistence tests
# Exercises Scraper::saveScrapedMetadataDirect against a real :memory:
# SQLite. This is the path BatchScrapeRunner's write worker runs on its
# own thread (Kartend-gnkb); the IDatabaseManager-backed
# saveScrapedMetadata is covered separately by test_scrapepersistence
# above. Both share the private mergeScrapedIntoExisting helper, but the
# direct path adds connection-validity guards and uses ItemMetadataStore /
# ItemArtworkStore directly rather than via the cache-invalidating
# IDatabaseManager facades.
kartend_add_test(NAME ScrapePersistenceDirect
  SOURCES modules/scraper/test_scrapepersistence_direct.cpp
  LINK kartend_data kartend_api kartend_utils
)

# ScrapeAssetDedup — pure dedup / CRC-short-circuit helpers extracted from
# ScrapeResultDialog (Kartend-dpehr). Exercises the shared/per-game asset
# probes, local-file hashing, SS hash-hint URL building, and the short-circuit
# sentinel check with no QDialog.
kartend_add_test(NAME ScrapeAssetDedup
  SOURCES modules/scraper/test_scrapeassetdedup.cpp
  LINK kartend_data kartend_api kartend_utils
)

# ScrapeArtProvenance — the `_shared/provenance.json` record of what Kartend
# wrote, and the pure catalogue-hash fetch plan a platform re-scrape runs
# before touching the network (Kartend-twq6j). Temp dirs only, no service.
kartend_add_test(NAME ScrapeArtProvenance
  SOURCES modules/scraper/test_scrapeartprovenance.cpp
  LINK kartend_data kartend_api kartend_utils
)

# ScraperRetryPolicy — pure transient-classification + backoff math for the
# bounded jeuInfos retry (Kartend-1rtrt). No network: the provider's
# timer-driven re-dispatch consumes these decisions.
kartend_add_test(NAME ScraperRetryPolicy
  SOURCES modules/scraper/test_scraperretrypolicy.cpp
  LINK kartend_data kartend_api kartend_utils
)

# HasheousLookupPayload — pure serializer for the outgoing Hasheous
# Lookup/ByHash JSON body (Kartend-fgd5k). No network, no response fixtures.
kartend_add_test(NAME HasheousLookupPayload
  SOURCES modules/scraper/test_hasheouslookuppayload.cpp
  LINK kartend_data kartend_api kartend_utils
)

# HasheousLookupResponse — pure parser for the Hasheous Lookup/ByHash reply
# body (Kartend-fgd5k). No network; the sample replies are written by hand.
kartend_add_test(NAME HasheousLookupResponse
  SOURCES modules/scraper/test_hasheouslookupresponse.cpp
  LINK kartend_data kartend_api kartend_utils
)

# ScrapeDownloadDispatcher — non-UI dedup/CRC/async-fetch orchestration
# extracted from ScrapeResultDialog (Kartend-dpehr). Driven by a fake provider,
# no QDialog: covers tally / partial-success skip / hash short-circuit /
# progress cadence / no-provider.
kartend_add_test(NAME ScrapeDownloadDispatcher
  SOURCES modules/scraper/test_scrapedownloaddispatcher.cpp
  LINK kartend_data kartend_api kartend_utils
)

# ScrapeWriteWorker connection-lifecycle + cross-thread write tests
# Exercises Scraper::ScrapeWriteWorker (the per-worker QSqlDatabase the
# BatchScrapeRunner write worker drives on its own QThread) against a REAL
# on-disk SQLite file under an isolated QStandardPaths sandbox. Covers that
# a queued performWrite persists the metadata + non-standard artwork rows,
# that a guard-rejected write leaves no partial metadata row, and that the
# worker's connection name is removed on closeConnection AND on destruction
# (no leaked QSqlDatabase handle). No DB mocking (docs/dev/testing.md).
kartend_add_test(NAME ScrapeWriteWorker
  SOURCES modules/scraper/test_scrapewriteworker.cpp
  LINK kartend_data kartend_api kartend_utils
)

# BatchScrapeRunner end-to-end integration with a real DatabaseManager
# Confirms the gnkb wiring (ScrapeWriteWorker on a separate thread + its
# own QSqlDatabase + IDatabaseManager::invalidateMetadataCacheItem hop
# back to the main thread) actually invalidates the metadata cache after
# a write. Without this assertion a regression in onWriteCompleted's
# invalidate call would silently leave the sidebar showing pre-scrape
# stale data and only surface as a user-reported bug. Source list
# mirrors test_databasemanager (real DB stack) plus the scraper sources.
kartend_add_test(NAME BatchScrapeRunnerIntegration
  SOURCES modules/scraper/test_batchscraperunner_integration.cpp
          modules/scraper/stubmetadataprovider.h
  LINK kartend_data kartend_api kartend_utils
)

# ScrapeSummaryTranslationExtraction (Kartend-ydalk) — runs the configured
# Qt lupdate on the production scrapesummaryformat.cpp into a temp .ts and
# asserts every completion-summary string is an active ScraperController
# message. Both paths come from CMake so no host path is baked in.
kartend_add_test(NAME ScrapeSummaryTranslationExtraction
  SOURCES modules/scraper/test_scrapesummarytranslationextraction.cpp
)
target_compile_definitions(test_scrapesummarytranslationextraction PRIVATE
  KARTEND_LUPDATE_EXECUTABLE="$<TARGET_FILE:Qt6::lupdate>"
  KARTEND_SCRAPE_SUMMARY_SOURCE="${PROJECT_SOURCE_DIR}/src/modules/data/scraper/core/scrapesummaryformat.cpp"
)

# TranslationUpdateTarget (Kartend-izis0) — runs the lupdate project this build
# generated for update_translations on a scratch copy of kartend_en.ts, and
# checks that it finds what `lupdate -recursive src` finds and keeps every
# translation. GenerateLUpdateProject.cmake is the target's own first step.
kartend_add_test(NAME TranslationUpdateTarget
  SOURCES core/test_translationupdatetarget.cpp
)
target_compile_definitions(test_translationupdatetarget PRIVATE
  KARTEND_LUPDATE_EXECUTABLE="$<TARGET_FILE:Qt6::lupdate>"
  KARTEND_LUPDATE_PROJECT_DIR="${PROJECT_BINARY_DIR}/.lupdate"
  KARTEND_LUPDATE_PROJECT_SCRIPT="${Qt6LinguistTools_DIR}/GenerateLUpdateProject.cmake"
  KARTEND_CMAKE_EXECUTABLE="${CMAKE_COMMAND}"
  KARTEND_BUILD_CONFIG="$<CONFIG>"
  KARTEND_SOURCE_ROOT="${PROJECT_SOURCE_DIR}"
)

# MusicBrainz parser tests
kartend_add_test(NAME MusicBrainzParser
  SOURCES modules/scraper/test_musicbrainzparser.cpp
  LINK kartend_data kartend_api kartend_utils
)

# ScreenScraper system cache tests (parser + on-disk round-trip)
kartend_add_test(NAME ScreenScraperSystemCache
  SOURCES modules/scraper/test_screenscrapersystemcache.cpp
  LINK kartend_data kartend_api kartend_utils
)

# ScreenScraper company registry tests (id→name accumulation + the
# manufacturer-name → on-disk company art resolution, Kartend-cnti4)
kartend_add_test(NAME ScreenScraperCompanyRegistry
  SOURCES modules/scraper/test_screenscrapercompanyregistry.cpp
  LINK kartend_data kartend_api kartend_utils
)

# Wikidata logo pipeline (Kartend-czna3): pure wire-shape helpers + the
# provider's two-hop fetchEntity through ProviderBase's fetch seam.
kartend_add_test(NAME WikidataLogoProvider
  SOURCES modules/scraper/test_wikidatalogoprovider.cpp
  LINK kartend_data kartend_api kartend_utils
)

# Wikidata P18 console photo retention (Kartend-5b5r1): the real provider
# offline through the fetch seam, ScraperService's entity pipeline, and the
# shared-art writer, with the config-wired platform picks left untouched.
kartend_add_test(NAME WikidataPlatformPhoto
  SOURCES modules/scraper/test_wikidataplatformphoto.cpp
  LINK kartend_data kartend_api kartend_utils
)

# Wikimedia User-Agent pin (Kartend-ylm86): every Wikidata / Wikipedia /
# Wikimedia Commons request the real WikidataLogoProvider builds, captured
# offline at ProviderBase's fetch seam, names Kartend, this build's version
# and the project URL. The expected version comes from the same VERSION-file
# PROJECT_VERSION the app is built with, under a name production never reads.
kartend_add_test(NAME test_wikimedia_user_agent
  SOURCES modules/scraper/test_wikimedia_user_agent.cpp
  LINK kartend_data kartend_api kartend_utils
)
target_compile_definitions(test_wikimedia_user_agent PRIVATE
  KARTEND_TEST_EXPECTED_VERSION="${PROJECT_VERSION}"
)

# Explicit platform wallpaper choice (Kartend-ji94z): the real entity
# coordinator offline with a synthetic Background-role platform asset keeps a
# marked wallpaper and replaces unmarked or stale-marked ones as before.
kartend_add_test(NAME EntityArtBackgroundChoice
  SOURCES modules/scraper/test_entityartbackgroundchoice.cpp
  LINK kartend_data kartend_api kartend_utils
)

# Wikidata units-sold-only platform retention (Kartend-5b5r1): the real
# provider offline through the fetch seam keeps an entity whose only usable
# data is the parsed P2664 quantity; an empty entity stays not-found.
kartend_add_test(NAME WikidataPlatformSpecs
  SOURCES modules/scraper/test_wikidataplatformspecs.cpp
  LINK kartend_data kartend_api kartend_utils
)

# ScreenScraper systems autodetect tests
kartend_add_test(NAME ScreenScraperSystems
  SOURCES modules/scraper/test_screenscrapersystems.cpp
  LINK kartend_data kartend_api kartend_utils
)

# ScreenScraper parser tests
kartend_add_test(NAME ScreenScraperParser
  SOURCES modules/scraper/test_screenscraperparser.cpp
  LINK kartend_data kartend_api kartend_utils
)
# Focused selection of the jeu.systeme identity cases (Kartend-8hw6f) from the
# same executable; ScreenScraperParser above still runs the whole suite.
add_test(NAME ScreenScraperSystemIdentity
  COMMAND test_screenscraperparser
    parseDetailResponse_systemIdentity
    parseDetailResponse_systemIdentityKeepsOtherFields)

# ScreenScraper quota tracker tests (Kartend-vyz9u): ssuser quota-block parsing
# + no-op-preserves-prior-snapshot behaviour, no HTTP.
kartend_add_test(NAME ScreenScraperQuota
  SOURCES modules/scraper/test_screenscraperquota.cpp
  LINK kartend_data kartend_api kartend_utils
)

# ScreenScraper systems-catalog cache / stale-fallback decision tests
kartend_add_test(NAME ScreenScraperCatalog
  SOURCES modules/scraper/test_screenscrapercatalog.cpp
  LINK kartend_data kartend_api kartend_utils
)

# ScreenScraper media-type catalog cache tests (Kartend-vyz9u): mediasJeuListe
# parse, case-insensitive lookup, and on-disk round-trip.
kartend_add_test(NAME ScreenScraperMediaTypeCache
  SOURCES modules/scraper/test_screenscrapermediatypecache.cpp
  LINK kartend_data kartend_api kartend_utils
)

# ScreenScraper provider request-URL/param construction tests (Kartend-hsboz):
# jeuInfos.php credential placement + system/rom/hash param mapping, no HTTP.
kartend_add_test(NAME ScreenScraperProvider
  SOURCES modules/scraper/test_screenscraperprovider.cpp
  LINK kartend_data kartend_api kartend_utils
)

# TMDB parser tests
kartend_add_test(NAME TmdbParser
  SOURCES modules/scraper/test_tmdbparser.cpp
  LINK kartend_data kartend_api kartend_utils
)

# Open Library parser tests
kartend_add_test(NAME OpenLibraryParser
  SOURCES modules/scraper/test_openlibraryparser.cpp
  LINK kartend_data kartend_api kartend_utils
)

# Steam storefront parser (Kartend-ksjx0): storesearch/appdetails JSON →
# candidates/ScrapedItem, success:false → not-found, media type mapping.
kartend_add_test(NAME SteamStoreParser
  SOURCES modules/scraper/test_steamstoreparser.cpp
  LINK kartend_data kartend_api kartend_utils
)

# Flathub appstream parser + provider identity (Kartend-2bzbu): appstream
# JSON → ScrapedItem (string timestamps, summary fallback, "Game" genre
# noise), null/{} → not-found, and the synchronous no-network lookup paths
# (app-id-shaped query, .kartlink stub target).
kartend_add_test(NAME FlathubParser
  SOURCES modules/scraper/test_flathubparser.cpp
  LINK kartend_data kartend_api kartend_utils
)

# Provider request-construction tests (searchUrl building + metadata) for
# the API-backed providers and the generic WebSearchProvider. Qt6::Network
# arrives transitively via kartend_utils — the provider ctors touch
# HttpClient::instance() (lazy singleton, no traffic).
kartend_add_test(NAME ProviderRequests
  SOURCES modules/scraper/test_providerrequests.cpp
  LINK kartend_data kartend_api kartend_utils
)

# Provider orchestration tests (Kartend-ym7z3): the request -> parse ->
# callback chain of MusicBrainz / Open Library / TMDB through the
# ProviderBase test fetch seam with canned JSON — request shape, error
# propagation, and guard paths. No network, no QNetworkAccessManager.
kartend_add_test(NAME ProviderOrchestration
  SOURCES modules/scraper/test_providerorchestration.cpp
  LINK kartend_data kartend_api kartend_utils
)

# ScreenScraperRegion: No-Intro region heuristic (pure, network-free).
kartend_add_test(NAME ScreenScraperRegion
  SOURCES modules/scraper/test_screenscraperregion.cpp
  LINK kartend_data kartend_api kartend_utils
)

# MetadataProviderRegistry tests
# Must compile the MusicBrainz provider too because the registry's
# builtIn() instantiates one. Qt6::Network is needed because the
# provider's ctor calls HttpClient::instance() (lazy singleton init,
# no network traffic during the test) which #includes QNetworkAccessManager.
kartend_add_test(NAME MetadataProviderRegistry
  SOURCES modules/scraper/test_metadataproviderregistry.cpp
  LINK kartend_data kartend_api kartend_utils
)
target_compile_definitions(test_metadataproviderregistry PRIVATE
  APP_VERSION="${PROJECT_VERSION}"
)

# HttpClient tests (Kartend-zy10 response-size cap). Runs a local
# QTcpServer that floods bytes after a minimal HTTP response header and
# verifies HttpClient aborts the reply once the cap is exceeded. The
# control-case test asserts a small response under the cap is delivered
# in full. Pure Qt::Network — no QHttpServer dependency (which isn't in
# Kartend's required Qt components and isn't guaranteed to be in CI).
kartend_add_test(NAME HttpClient
  SOURCES modules/scraper/test_httpclient.cpp
  LINK kartend_data kartend_api kartend_utils
)

# LauncherProbe tests
kartend_add_test(NAME LauncherProbe
  SOURCES utils/fs/test_launcherprobe.cpp
  LINK kartend_utils
)

# LauncherUtils::launcherPathIssues — drives the items-toolbar warning
# badge tooltip + the launch-gate dialog body (Kartend-w2n0).
kartend_add_test(NAME LauncherPathIssues
  SOURCES utils/app/test_launcherpathissues.cpp
  LINK kartend_utils
)

# DatLookup tests (Logiqx + MAME listxml DAT parsers + indexed store)
kartend_add_test(NAME DatLookup
  SOURCES modules/dat/test_datlookup.cpp
  LINK kartend_data kartend_api kartend_utils
)
# Focused selection of the MAME listxml machine-record cases (Kartend-tnt0l)
# from the same executable; DatLookup above still runs the whole suite.
add_test(NAME datlookup_machine_metadata
  COMMAND test_datlookup
    mameMachineKeepsAllFields
    mameMachineClassifiesBiosDeviceMechanicalNonRunnable
    mameMachineDefaultsForOmittedOrMalformedData
    mameMachineListsMachinesWithoutRoms
    mameMachineParseKeepsPerRomRecords
    mameMachineParseReportsErrors)

# DatCache tests (on-disk sqlite cache for parsed DAT files)
kartend_add_test(NAME DatCache
  SOURCES modules/dat/test_datcache.cpp
  LINK kartend_data kartend_api kartend_utils
)
# Focused selection of the MAME machine-record cache cases (Kartend-tnt0l)
# from the same executable; DatCache above still runs the whole suite.
add_test(NAME datcache_machine_metadata
  COMMAND test_datcache
    machineRecordsRoundTripThroughReopen
    machineLookupIsScopedToSuppliedSources
    machineRowsFollowReplacementAndClearAll
    previousSchemaCacheReingestsMachines
    nonMameIngestStoresNoMachines)

# MAME listxml <disk> parsing + DatCache round-trip (Kartend-xu36n)
kartend_add_test(NAME MameDiskParsing
  SOURCES modules/dat/test_mamediskparsing.cpp
  LINK kartend_data kartend_api kartend_utils
)

# Logiqx + clrmamepro <disk> parsing (Kartend-xu36n)
kartend_add_test(NAME DatDiskParsing
  SOURCES modules/dat/test_datdiskparsing.cpp
  LINK kartend_data kartend_api kartend_utils
)

# Logiqx + clrmamepro + MAME <disk> rows in the DAT cache (Kartend-xu36n)
kartend_add_test(NAME DatDiskCache
  SOURCES modules/dat/test_datdiskcache.cpp
  LINK kartend_data kartend_api kartend_utils
)

# DatCollectionMatch tests (pure DAT-to-collection match scoring)
kartend_add_test(NAME DatCollectionMatch
  SOURCES modules/dat/test_datcollectionmatch.cpp
  LINK kartend_data kartend_api kartend_utils
)

# DatLibraryScan tests (watched-folder proposals, Kartend-m6qsb.5)
kartend_add_test(NAME DatLibraryScan
  SOURCES modules/dat/test_datlibraryscan.cpp
  LINK kartend_data kartend_api kartend_utils
)

kartend_add_test(NAME DatLibraryDirectoryDiscovery
  SOURCES modules/dat/test_datlibrarydirectorydiscovery.cpp
  LINK kartend_data kartend_api kartend_utils
)

# NoIntroParse tests (DAT-o-MATIC page parsing, Kartend-m6qsb.16)
kartend_add_test(NAME NoIntroParse
  SOURCES modules/dat/test_nointroparse.cpp
  LINK kartend_data kartend_api kartend_utils
)

# NoIntroDownloader tests (pack extraction; network flow is runtime-gated)
kartend_add_test(NAME NoIntroDownloader
  SOURCES modules/dat/test_nointrodownloader.cpp
  LINK kartend_data kartend_api kartend_utils
)

# DatPackImport tests (source-agnostic import, Kartend-m6qsb.22)
kartend_add_test(NAME DatPackImport
  SOURCES modules/dat/test_datpackimport.cpp
  LINK kartend_data kartend_api kartend_utils
)

# RedumpParse tests (redump.org systems-index parsing, Kartend-m6qsb.23)
kartend_add_test(NAME RedumpParse
  SOURCES modules/dat/test_redumpparse.cpp
  LINK kartend_data kartend_api kartend_utils
)

