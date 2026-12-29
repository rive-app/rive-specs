# Fetches a pinned Maven archive into the cache and adds it to the build. d8
# refuses a class it is given twice, so a library joins once.
MAVEN_ARTIFACTS=()
maven_archive() {
    local digest=$1 artifact=$2 listed archive
    archive="$EVI_DIR/dependencies/android_maven/$artifact"
    for listed in "${MAVEN_ARTIFACTS[@]}"; do
        if [[ $listed == "$artifact" ]]; then
            if [[ $(sha256 "$archive") != "$digest" ]]; then
                echo "evi: $artifact is listed with two checksums" >&2
                exit 1
            fi
            return
        fi
        if [[ ${listed%/*/*} == "${artifact%/*/*}" && ${listed%/*} != "${artifact%/*}" ]]; then
            echo "evi: $listed and $artifact are two versions of one library" >&2
            exit 1
        fi
    done
    MAVEN_ARTIFACTS+=("$artifact")
    if [[ ! -f "$archive" || $(sha256 "$archive") != "$digest" ]]; then
        mkdir -p "${archive%/*}"
        # Google hosts its own and AndroidX archives, Maven Central the rest.
        local central
        central=$(curl -fsSL "https://repo.maven.apache.org/maven2/$artifact" -o download.archive 2>&1) ||
            curl -fsSL "https://dl.google.com/dl/android/maven2/$artifact" -o download.archive ||
            { echo "$central" >&2; exit 1; }
        if [[ $(sha256 download.archive) != "$digest" ]]; then
            echo "evi: $artifact failed its checksum" >&2
            exit 1
        fi
        mv download.archive "$archive"
    fi
    if [[ "$archive" == *.aar ]]; then
        JAVA_AARS+=("$archive")
    else
        JAVA_JARS+=("$archive")
    fi
    # d8 keeps classes only. OkHttp loads the suffix list relative to its class.
    if [[ "$artifact" == com/squareup/okhttp3/okhttp/* ]]; then
        unzip -qo "$archive" okhttp3/internal/publicsuffix/{publicsuffixes.gz,NOTICE} -d java_resources
    fi
}

# The preview player and offline apps do not need a WebSocket client.
if [[ -f assets/rive_cloud ]]; then
    JAVA_SOURCES+=("$APP_DIR"/android/cloud/*.java)
    while read -r digest artifact; do
        maven_archive "$digest" "$artifact"
    done < "$APP_DIR/android/cloud/sockets.sha256"

    {
        echo "OkHttp, Okio, Kotlin standard library and JetBrains annotations"
        cat "$APP_DIR/../../rasc/animascript/std/LICENSE"
    } > java_resources/THIRD_PARTY_LICENSES.txt
fi

# The Java side of the app's runtime extensions, as `rive build` listed it.
extensions_java="${RIVE_PLAYER_RUNTIME_EXTENSIONS:-}"
extensions_java="${extensions_java%/*}/app_runtime_extensions_java.txt"
if [[ -f "$extensions_java" ]]; then
    while read -r kind value; do
        case $kind in
            source) JAVA_SOURCES+=("$value") ;;
            archive) maven_archive $value ;;
        esac
    done < "$extensions_java"
fi
