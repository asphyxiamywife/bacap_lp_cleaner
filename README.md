```
sudo apt install libzip-dev
cc -o clean_zip clean_zip.c -lzip
```

```
brew install libzip
cc -o clean_zip clean_zip.c -I/opt/homebrew/include -L/opt/homebrew/lib -lzip
```

```
./clean_zip /path/to/bacap_lp.zip
```
