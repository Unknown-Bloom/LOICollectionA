# Quick Start

## Installing LOICollectionA

This section is divided into two parts: `manual installation` and `lip installation`  
In most cases, it is usually recommended to use `lip installation`  
However, in some special cases, `manual installation` is quicker than `lip installation`

### lip Installation

> [!WARNING]
> Before installation, please make sure `lip` is properly installed and the server is configured

- Run the following command in the server root directory to install LOICollectionA

```bash
lip install github.com/Unknown-Bloom/LOICollectionA
```

- To install a specific version, run the following command

```bash
lip install github.com/Unknown-Bloom/LOICollectionA@v1.18.1
```

- To update the version, run the following command

```bash
lip install --upgrade github.com/Unknown-Bloom/LOICollectionA
```

> [!TIP]
> When updating the version, please make sure whether the target version requires data migration.  
> If data migration is required, please back up the plugin data first, then find the migration script for the corresponding version in the `scripts/migrate` folder of the `Github` repository (such as `migrate147.py`, `migrate162.py`, `migrate170.py`, `migrate1100.py`, and `migrate_block.py` for the 1.17.0 block-storage rework), and perform the data migration according to the [instructions](../course/migrate.md).

- After installation, you can find the LOICollectionA installation files in the `plugins` folder
- Double-click the `bedrock_server_mod.exe` file in the server root directory to start the server
- In the server terminal, you should be able to see the LOICollection startup log

---

### Manual Installation

> **Currently LOICollectionA depends on the following prerequisite libraries**

| Name | Version |
| --- | --- |
| LeviLamina | 26.60.12 |

> Please manually download the version-compatible prerequisite components. If you are unsure about version compatibility, it is recommended to use lip installation instead.

1. Go to Minebbs or Github Release to download the latest version of LOICollectionA
2. Extract the downloaded `LOICollectionA-server-windows-x64.zip`
3. Move the extracted `LOICollectionA` folder to the `plugins` folder
4. Double-click the `bedrock_server_mod.exe` file in the server root directory to start the server
5. In the server terminal, you should be able to see the LOICollection startup log

---

## Installing LOICollectionA-Expand

> [!NOTE]
> The installation steps below are similar to those for LOICollectionA; only the lip installation method is provided here for reference.

### Installation Instructions

> [!WARNING]
> Before installation, please make sure `lip` is properly installed and the server is configured

- Run the following command in the server root directory to install LOICollectionA

```bash
lip install github.com/Unknown-Bloom/LOICollectionA-Expand
```

- To install a specific version, run the following command

```bash
lip install github.com/Unknown-Bloom/LOICollectionA-Expand@v1.0.1
```

- To update the version, run the following command

```bash
lip install --upgrade github.com/Unknown-Bloom/LOICollectionA-Expand
```

> [!TIP]
> Honestly, does anyone even read this? qwq
