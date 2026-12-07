plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.basegamer.client"
    compileSdk = 35

    defaultConfig {
        applicationId = "com.basegamer.client"
        minSdk = 26
        targetSdk = 35
        versionCode = 18
        versionName = "1.6"
    }

    // Assinatura automática (GitHub Actions): a chave vem de variáveis de ambiente. No Android Studio continua
    // valendo o "Generate Signed APK" com a chave da pasta "chave" (que nunca vai para o GitHub).
    val ks = System.getenv("BG_KEYSTORE")
    if (ks != null) {
        signingConfigs {
            create("ci") {
                storeFile = file(ks)
                storePassword = System.getenv("BG_KEYSTORE_PASSWORD")
                keyAlias = System.getenv("BG_KEY_ALIAS") ?: "basegamer"
                keyPassword = System.getenv("BG_KEYSTORE_PASSWORD")
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            if (ks != null) signingConfig = signingConfigs.getByName("ci")
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }
}

dependencies {
    // Leitor de QR code do Google: abre a câmera numa tela própria, sem pedir permissão de câmera ao app.
    implementation("com.google.android.gms:play-services-code-scanner:16.1.0")
}

// O caminho do vídeo continua só com o Android puro (nenhuma biblioteca no meio).
