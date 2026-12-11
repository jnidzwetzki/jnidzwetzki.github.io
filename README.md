# My website based on Type on Strap 🎨

```
apt-get install ruby-dev ruby-bundler
bundle install

export PATH=$PATH:./vendor/bundle/ruby/3.1.0/bin/

bundle exec jekyll serve
bundle exec jekyll serve --host=0.0.0.0

# Update remote
git remote add template https://github.com/sylhare/Type-on-Strap
git fetch --all
git merge template/master
```

# Ideas
* PostgreSQL Sandbox
* PostgreSQL and Custom Nodes - From Path to Plan
* Scanner
* Temporal store
* Serializibility
* endbr64