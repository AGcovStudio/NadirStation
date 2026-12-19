#include "planpage.h"

PlanPage::PlanPage(QComboBox* satellites,QComboBox* inputs) {
    for(int i=0;i<satellites->count();++i) {
        const int id=satellites->itemData(i).toInt();
        if(id<=0 || id==26) continue;
        const auto text=satellites->itemText(i);
        sat->addItem(text.section(" · ",0,(id==19 || id==20 || id==22 || id==23)?1:0),id);
    }
    for(int i=0;i<inputs->count();++i) if(i!=2) source->addItem(inputs->itemText(i),i);
    source->setCurrentIndex(std::max(0,source->findData(inputs->currentIndex())));
    for(auto* box:{zone,clock}) {
        box->addItem("Auto (computer)",QByteArray("system"));
        box->addItem("UTC",QByteArray("UTC"));
        for(const auto& id:QTimeZone::availableTimeZoneIds())
            if(id!="UTC") box->addItem(QString::fromUtf8(id),id);
        box->setMaxVisibleItems(15);
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(15);
    }
    repeat->addItem("Once",0);
    repeat->addItem("Daily",1440);
    repeat->addItem("Hourly",60);
    repeat->addItem("Every 3 hours",180);
    date->setDisplayFormat("yyyy-MM-dd");
    date->setCalendarPopup(true);
    for(auto* box:{from,until}) box->setDisplayFormat("HH:mm");
    auto* layout=new QVBoxLayout(this);
    layout->setContentsMargins(16,12,16,12);
    layout->setSpacing(12);
    auto* top=new QHBoxLayout;
    auto* title=new QLabel("Plan");
    title->setStyleSheet("font-size:22px;font-weight:600");
    top->addWidget(title);
    top->addStretch();
    top->addWidget(new QLabel("Display time"));
    top->addWidget(zone);
    top->addSpacing(12);
    top->addWidget(preset);
    top->addWidget(run);
    run->setStyleSheet("QPushButton{background:#2c6947;color:white;padding:6px 15px}");
    layout->addLayout(top);
    auto* times=new QHBoxLayout;
    times->addWidget(summary);
    times->addStretch();
    times->addWidget(next);
    layout->addLayout(times);
    timeline->setFixedHeight(69);
    timeline->installEventFilter(this);
    layout->addWidget(timeline);
    auto* body=new QHBoxLayout;
    body->setSpacing(14);
    auto* left=new QVBoxLayout;
    auto* heading=new QHBoxLayout;
    heading->addWidget(new QLabel("Schedule"));
    heading->addStretch();
    heading->addWidget(new QLabel("Rule time zone"));
    heading->addWidget(clock);
    heading->addWidget(add);
    left->addLayout(heading);
    table->setHorizontalHeaderLabels({"State","Decoder","First window","Repeat","Receiver"});
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->hide();
    table->verticalHeader()->setDefaultSectionSize(40);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setStretchLastSection(true);
    table->horizontalHeader()->setMinimumSectionSize(72);
    table->setShowGrid(false);
    table->setAlternatingRowColors(true);
    left->addWidget(table,3);
    left->addWidget(new QLabel("Activity"));
    log->setReadOnly(true);
    log->setMaximumBlockCount(250);
    left->addWidget(log,2);
    body->addLayout(left,2);
    auto* right=new QVBoxLayout;
    auto* form=new QFormLayout(editor);
    form->setContentsMargins(8,4,8,4);
    form->setVerticalSpacing(12);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->addRow(new QLabel("Rule settings"));
    form->addRow("Decoder",sat);
    form->addRow("Receiver",source);
    form->addRow("Repeat",repeat);
    form->addRow("Date",date);
    form->addRow("First start",from);
    form->addRow("First stop",until);
    form->addRow("",enabled);
    auto* actions=new QHBoxLayout;
    actions->addWidget(remove);
    actions->addWidget(save);
    form->addRow(actions);
    right->addWidget(editor);
    auto* help=new QLabel("Rules use the schedule time zone. Products are finalized before each switch. Keep NADIR Station open to run the plan.");
    help->setWordWrap(true);
    help->setStyleSheet("color:#acb6c1;padding:8px");
    right->addWidget(help);
    message->setWordWrap(true);
    message->setStyleSheet("color:#efc37b;padding:8px");
    right->addWidget(message);
    right->addStretch();
    body->addLayout(right,1);
    layout->addLayout(body,1);
    const auto state=QSettings("AGcov","NadirStation").value("plan/v1").toMap();
    zone->setCurrentIndex(std::max(0,zone->findData(state.value("zone"))));
    clock->setCurrentIndex(std::max(0,clock->findData(state.value("clock"))));
    for(const auto& value:state.value("rules").toList()) {
        const auto map=value.toMap();
        PlanRule r{map["sat"].toInt(),map["source"].toInt(),map["start"].toInt(),map["duration"].toInt(),
                   map["period"].toInt(),map["enabled"].toBool(),map["date"].toDate()};
        if(valid(r,-1)) rules.append(r);
    }
    connect(repeat,&QComboBox::currentIndexChanged,this,[this]{date->setEnabled(!repeat->currentData().toInt());});
    connect(table,&QTableWidget::currentCellChanged,this,[this](int row,int,int,int){if(row>=0) edit(row);});
    connect(add,&QPushButton::clicked,this,[this]{table->setCurrentCell(-1,-1);edit(-1);});
    connect(remove,&QPushButton::clicked,this,[this]{
        if(editing<0) return;
        rules.removeAt(editing);
        rebuild(rules.empty()?-1:0);
    });
    connect(save,&QPushButton::clicked,this,[this]{
        const int begin=QTime(0,0).secsTo(from->time())/60;
        const int end=QTime(0,0).secsTo(until->time())/60;
        PlanRule r{sat->currentData().toInt(),source->currentData().toInt(),begin,(end-begin+1440)%1440,
                   repeat->currentData().toInt(),enabled->isChecked(),date->date()};
        if(!valid(r,editing)) {
            message->setText("Check for overlapping rules, equal times or a window longer than the repeat interval.");
            return;
        }
        if(editing<0) {editing=rules.size();rules.append(r);}
        else rules[editing]=r;
        rebuild(editing);
    });
    connect(preset,&QPushButton::clicked,this,[this]{
        if(!rules.empty() && QMessageBox::question(this,"ELEKTRO-L preset",
            "Replace the current schedule with eight HRIT / LRIT cycles per UTC day?")!=QMessageBox::Yes) return;
        clock->setCurrentIndex(1);
        const int input=source->currentData().toInt();
        rules={{15,input,0,30,180,true,{}},{14,input,30,150,180,true,{}}};
        rebuild(0);
        note("ELEKTRO-L · UTC · HRIT 00:00–00:30 / LRIT 00:30–03:00 · every 3 hours");
    });
    const auto changed=[this]{lastView.clear();persist();refresh(QDateTime::currentDateTimeUtc());};
    connect(zone,&QComboBox::currentIndexChanged,this,changed);
    connect(clock,&QComboBox::currentIndexChanged,this,changed);
    connect(run,&QPushButton::clicked,this,[this]{
        if(running) {pause("Plan paused.");return;}
        if(draining || !available()) {message->setText("Wait for the receiver and decoder to stop.");return;}
        if(std::none_of(rules.begin(),rules.end(),[](const PlanRule& r){return r.enabled;})) {
            message->setText("Add or enable a rule first.");return;
        }
        running=true;
        editor->setEnabled(false);
        clock->setEnabled(false);
        preset->setEnabled(false);
        add->setEnabled(false);
        message->clear();
        run->setText("Pause plan");
        note("Plan started");
        tick(QDateTime::currentDateTimeUtc());
    });
    rebuild(rules.empty()?-1:0);
    connect(&timer,&QTimer::timeout,this,[this]{tick(QDateTime::currentDateTimeUtc());});
    timer.start(1000);
}
